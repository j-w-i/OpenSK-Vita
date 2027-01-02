/* Small repairs for local, grounded movement. Never write an alternate
 * destination into a quest, a saved position or the actor's home. */
static int ground_mover(const Actor *a) {
    return a->scale > 0.f && !a->hover && !a->swimming && !a->rag && !a->km_on &&
        !a->combat_dead && !a->furn_state && !a->fall_v && !a->drop_v && !a->kb_t &&
        !(G.sets[a->set].set_flags & (OSK_ASET_FLOAT | OSK_ASET_SWIM | OSK_ASET_DRAGON));
}

/* At the base of a chipped step the foot ray can hit the lower floor
 * while a steep face cuts directly through the capsule axis. The normal
 * sweep then rejects every heading. Only move towards the low side of
 * a measured short rim, never through the high side or across a void. */
static int rim_exit(const Actor *a,const OskCollisionWorld *w,f32 r,f32 h,f32 length,f32 to[3]) {
    const f32 *p=a->pos, start[3]={p[0],p[1],p[2]+80.f};
    OskRayHit rim,top;
    if (!osk_collision_floor(w,start,80.f,&rim) || rim.terrain || !rim.shape ||
        rim.normal[2]<.06f || rim.normal[2]>.35f) return 0;
    const f32 rise=rim.point[2]-p[2], len=hypotf(rim.normal[0],rim.normal[1]);
    if (rise<=ACTOR_STEP_HEIGHT || rise>fminf(72.f,h*.6f) || len<.9f) return 0;
    const f32 x=rim.normal[0]/len,y=rim.normal[1]/len, apron=rise*rim.normal[2]/len;
    if (apron>18.f) return 0;
    const f32 behind[3]={p[0]-x*12.f,p[1]-y*12.f,p[2]+80.f};
    if (!osk_collision_floor(w,behind,80.f,&top) || top.terrain || top.normal[2]<.8f ||
        top.point[2]<rim.point[2]-.5f || top.point[2]>p[2]+72.f) return 0;
    const f32 d=r+length+apron+1.5f, motion[3]={x*d,y*d,0.f};
    const OskCapsule body={r,h};
    if (d>64.f || !osk_actor_clear_rim(w,&body,p,motion,&rim,top.point[2])) return 0;
    to[0]=p[0]+motion[0]; to[1]=p[1]+motion[1];
    return 1;
}

/* Lift the probe off the ground to avoid treating the downhill edge of a
 * foot as an embedded torso. Check both ends of a wolf even at rest. */
static int rock_fit(Actor *a,const OskCollisionWorld *w,int initial) {
    if (!w || (initial && G.loc.cell) || !ground_mover(a) || a->q_dir || a->q_still || a->qi_slot>=0 || a->fol_owned) return 0;
    const OskBodyShape *b=body_of(a);
    const f32 r=b->radius*a->scale, length=b->half_len*a->scale, h=b->height*a->scale;
    if (r<4.f || h<2.f*r+8.f || r>60.f) return 0;
    const f32 lift=fminf(h-2.f*r, fminf(26.f,h*.27f));
    OskCapsule cap={r,h-lift};
    f32 to[3]={a->pos[0],a->pos[1],a->pos[2]+lift};
    const int rim=!initial && length<=fminf(12.f,r*.5f) && rim_exit(a,w,r,h,length,to);
    const int pushed=rim || osk_collision_depenetrate(w,&cap,to,1.f);
    if (fabsf(to[2]-a->pos[2]-lift)>6.f) return 0;
    to[2]=a->pos[2];
    int ends=0;
    if (length>24.f) ends=osk_body_fit_walls(w,to,a->heading,r+length,body_knee(a));
    if (!pushed && !ends) return 0;
    const f32 dx=to[0]-a->pos[0],dy=to[1]-a->pos[1],d=hypotf(dx,dy);
    if (d<.5f || d>fminf(64.f,r+length+(rim?20.f:2.f))) return 0;
    /* Never move through a second surface or out over a drop. */
    if (!rim && actor_wall(a,w,to[0],to[1],NULL)) return 0;
    f32 z=a->pos[2];
    const int n=(int)ceilf(d/10.f);
    for (int i=1;i<=n;i++) {
        f32 k=(f32)i/(f32)n, p[3]={a->pos[0]+dx*k,a->pos[1]+dy*k,z};
        OskRayHit hit;
        if (!ground_ray(w,p[0],p[1],z+13.f,26.f,&hit) || fabsf(hit.point[2]-a->pos[2])>20.f) return 0;
        p[2]=z=hit.point[2];
        if (G.nav_ok && osk_nav_blocked(p)) return 0;
    }
    f32 check[3]={to[0],to[1],z+lift};
    if (osk_collision_depenetrate(w,&cap,check,0.f)) return 0;
    /* A recovered animal must not be pushed immediately into a new
     * obstruction at the other end. */
    if (length>24.f) {
        check[2]=z;
        if (osk_body_fit_walls(w,check,a->heading,r+length,body_knee(a))) return 0;
        const f32 origin[3]={to[0],to[1],z+body_knee(a)};
        for (int end=-1;end<=1;end+=2) {
            const f32 dir[3]={end*sinf(a->heading),end*cosf(a->heading),0};
            OskRayHit hit;
            if (osk_collision_raycast(w,origin,dir,r+length-.5f,&hit) && fabsf(hit.normal[2])<.5f) return 0;
        }
    }
    to[2]=z;
    memcpy(a->pos,to,sizeof to);
    a->on_terrain=1;
    if (!initial) {
        a->cpath_i=a->cpath_n=0;
        a->local_t=a->chase_look=a->chase_hold=a->chase_stuck=0.f;
        if (!a->cnav_ticket) a->cpath_retry=0.f;
    }
    return 1;
}

/* A centre ray can go between adjoining collision pieces. Only bridge
 * a seam supported from BOTH sides within less than half a foot radius. */
static int stair_seam(const OskCollisionWorld *w, f32 x,f32 y,f32 z,f32 ux,f32 uy,f32 r,int down,f32 *floor) {
    const f32 gap=fminf(8.f,r*.42f);
    OskRayHit back,front;
    if (!ground_ray(w,x-ux*gap,y-uy*gap,z+8.f,16.f,&back) ||
        !ground_ray(w,x+ux*gap,y+uy*gap,z+32.5f,down?64.6f:40.f,&front) ||
        fabsf(front.point[2]-back.point[2])>32.05f ||
        (down && front.point[2]>z+3.f)) return 0;
    *floor=back.point[2];
    return 1;
}

/* A coarse nav floor can mask a stone step as clutter. Require a second
 * rise on the same approach, or a scaled step with a real landing. */
static f32 stair_ground(const Actor *a,const OskCollisionWorld *w,f32 x,f32 y,f32 ux,f32 uy,f32 old,int *ok) {
    if (!w || !ground_mover(a)) return old;
    const f32 z=a->pos[2];
    /* On an ascending route the walkable ray sometimes falls through a
     * short, steep stair nose to a completely different floor underneath.
     * Use the true surface only between nearby treads of the same piece.
     * Never substitute a navigation height for a missing surface. */
    if (G.nav_ok && a->combat_target[2]>z+2.f && (!*ok || old<z-2.f || old>z+10.f)) {
        const f32 p[3]={x,y,z+32.1f};
        OskRayHit face;
        f32 nz;
        if (osk_collision_floor(w,p,54.f,&face) && !face.terrain &&
            face.normal[2]>=.48f && face.normal[2]<ACTOR_WALK_COS &&
            face.normal[0]*ux+face.normal[1]*uy<-.1f &&
            osk_nav_over(face.point,&nz) && fabsf(nz-face.point[2])<=24.f) {
            f32 tread[2];
            const f32 k=1.f / hypotf(face.normal[0],face.normal[1]);
            for (int side=0;side<2;side++) {
                int found=0;
                for (int i=1;i<=5;i++) {
                    const f32 d=(side?-4.f:4.f)*i*k;
                    OskRayHit h;
                    if (ground_ray(w,x+d*face.normal[0],y+d*face.normal[1],z+32.1f,65.f,&h) &&
                        h.owner==face.owner && !h.terrain && h.normal[2]>=.85f) {
                        tread[side]=h.point[2];
                        found=1;
                        break;
                    }
                }
                if (!found) break;
                if (side && tread[1]-tread[0]<=32.05f && tread[0]<=face.point[2] &&
                    tread[1]>=face.point[2] && tread[1]-tread[0]>=4.f) {
                    *ok=1;
                    return face.point[2];
                }
            }
        }
    }
    const int down=a->combat_target[2]<z-2.f;
    if (!*ok || old<z-(down?32.05f:40.f)) {
        f32 support;
        if (stair_seam(w,x,y,z,ux,uy,body_of(a)->radius*a->scale,down,&support)) {
            *ok=1;
            return support;
        }
        return old;
    }
    if (old>z+1.f || a->combat_target[2]<=z+8.f) return old;
    OskRayHit hit;
    if (!ground_ray(w,x,y,z+38.5f,36.5f,&hit) || hit.terrain) return old;
    const f32 h=hit.point[2];
    if (h>z+32.05f) {
        const f32 lo[3]={x-1.f,y-1.f,h-1.f}, hi[3]={x+1.f,y+1.f,h+1.f};
        if (h-z>38.05f || h-z>32.f*osk_collision_scale_in(w,lo,hi,hit.shape,hit.owner)+.05f) return old;
    }
    OskRayHit next;
    if (!ground_ray(w,x+ux*8.f,y+uy*8.f,h+4.f,8.f,&next)) return old;
    if (h>z+32.05f) return h;
    for (int k=1;k<=3;k++)
        if (ground_ray(w,x+ux*16.f*k,y+uy*16.f*k,h+32.5f,30.f,&next)) return h;
    return old;
}

/* With no route, cross the nav boundary only onto a measured incline.
 * This test grants no movement on its own. The regular body, ground and
 * closed-door checks still run for each actual stride. */
static int stair_at_edge(const Actor *a,const OskCollisionWorld *w,f32 ux,f32 uy) {
    if (!w || !ground_mover(a) || fabsf(a->combat_target[2]-a->pos[2])<6.f) return 0;
    f32 z=a->pos[2];
    const int down=a->combat_target[2]<z;
    for (int i=1;i<=4;i++) {
        f32 p[3]={a->pos[0]+ux*i*8.f,a->pos[1]+uy*i*8.f,z};
        OskRayHit h;
        if (down) {
            /* The floor of the room below an open riser is not a tread.
             * Require local support through the whole approach. */
            if (ground_ray(w,p[0],p[1],z+3.5f,35.6f,&h)) z=h.point[2];
            else if (!stair_seam(w,p[0],p[1],z,ux,uy,body_of(a)->radius*a->scale,1,&z)) return 0;
        } else {
            if (!ground_ray(w,p[0],p[1],z+32.5f,36.f,&h)) return 0;
            z=h.point[2];
        }
        p[2]=z;
        if (osk_nav_blocked(p)) return 0;
    }
    return down ? z<a->pos[2]-4.f : z>a->pos[2]+4.f;
}
