/* A single broad stone tread can lead to the lower floor. Unlike a
 * flight, it has no second descent to confirm it. Check both sides of
 * the landing and the first steps out towards the target. */
static int landing_tread(const Actor *a,const OskCollisionWorld *w,const f32 q[3],
                         const OskCapsule *cap,f32 ux,f32 uy) {
    const f32 dx=a->combat_target[0]-q[0],dy=a->combat_target[1]-q[1];
    const f32 dist=hypotf(dx,dy),half=cap->radius*.65f;
    const f32 advance=fminf(40.f,dist);
    if (dist<1.f) return 0;
    const f32 exit[3]={dx*advance/dist,dy*advance/dist,0.f};
    if (osk_actor_sweep_wall(w,cap,q,exit,fminf(ACTOR_STEP_HEIGHT,cap->height*.4f),NULL)) return 0;
    for (int side=-1;side<=1;side+=2) {
        OskRayHit hit;
        const f32 x=q[0]-uy*half*side, y=q[1]+ux*half*side;
        if (!ground_ray(w,x,y,q[2]+5.f,10.f,&hit)) return 0;
    }
    f32 z=q[2];
    for (int j=1;j<=5;++j) {
        f32 at[3]={q[0]+exit[0]*j*.2f,q[1]+exit[1]*j*.2f,z};
        OskRayHit hit;
        if (!ground_ray(w,at[0],at[1],z+4.f,36.05f,&hit)) return 0;
        at[2]=z=hit.point[2];
        if (z<a->combat_target[2]-16.f || (G.nav_ok && osk_nav_blocked(at))) return 0;
    }
    return 1;
}

/* A melee target can be within reach in plan view but several steps
 * below. Look for the top of the flight around the fighter, not just
 * under the next stride. If the nav path runs into a corner, look for a
 * short supported sidestep on the same floor. Neither grants a drop link.
 * No actor copies, allocation, or new navigation requests in this probe. */
static int landing_find(Actor *a, const OskCollisionWorld *w, const f32 *way, int down) {
    const f32 *p=a->pos, *target=a->combat_target;
    const f32 radius=body_of(a)->radius*a->scale;
    const f32 ex=target[0]-p[0], ey=target[1]-p[1], d=fmaxf(1.f,hypotf(ex,ey));
    const f32 wx=way?way[0]-p[0]:ex, wy=way?way[1]-p[1]:ey;
    const f32 len=hypotf(wx,wy), look=fminf(1.f,56.f/fmaxf(1.f,len));
    const int blocked=len>1.f && actor_wall(a,w,p[0]+wx*look,p[1]+wy*look,NULL);
    if (!down && !blocked) return 0;
    /* A blocked direct ray is enough to try a sidestep while a path is
     * unavailable. Require a supported nav floor, then check the exit. */
    const int sidestep=blocked && G.nav_ok && osk_nav_over(p,NULL);
    if (!down && !sidestep) return 0;
    const f32 height=body_of(a)->height*a->scale;
    const OskCapsule cap={radius,fmaxf(height,2.f*radius)};
    const f32 forward[3]={wx*look,wy*look,0.f};
    f32 best=-10000.f;
    int lip=0;
    for (int k=0;k<16;k++) {
        const f32 h=(f32)k*.39269908f, ux=sinf(h), uy=cosf(h);
        const f32 towards=(ex*ux+ey*uy)/d;
        f32 z=p[2];
        int drops=0, last_drop=0;
        for (int j=1;j<=14 || (j<=16 && down && drops==1);j++) {
            const f32 dist=8.f*(f32)j;
            f32 q[3]={p[0]+dist*ux,p[1]+dist*uy,z};
            OskRayHit hit;
            if (ground_ray(w,q[0],q[1],z+(down?3.5f:10.f),down?35.6f:20.f,&hit)) q[2]=hit.point[2];
            else if (!down || !stair_seam(w,q[0],q[1],z,ux,uy,radius,1,&q[2])) break;
            if (G.nav_ok && osk_nav_blocked(q)) break;
            if (z-q[2]>3.f) {
                const f32 prev[3]={q[0]-ux*8.f,q[1]-uy*8.f,z};
                if (osk_actor_descent_blocked(w,&cap,q,prev,fminf(ACTOR_STEP_HEIGHT,height*.4f),NULL)) {
                    if (!drops && j<=6 && towards>.6f) lip=1;
                    break;
                }
                drops++;
                last_drop=j;
            }
            z=q[2];
            const f32 fall=p[2]-z;
            if ((down && z<target[2]-32.f) || (!down && fabsf(fall)>16.f)) break;
            const int stairs=down && drops>=2 && fall>=16.f;
            /* Try a single step after the centre has moved onto the
             * lower surface. Keep preference for a full flight. */
            const int tread=down && drops==1 && fall>=8.f && fall<=ACTOR_STEP_HEIGHT+.05f &&
                j>=last_drop+2 && towards>-.1f && best<256.f;
            if (!stairs && !tread && (!sidestep || dist<48.f || fabsf(fall)>16.f || towards<-.3f)) continue;
            if (!stairs && !tread && j%4!=0 && j!=14) continue;
            /* Prefer sustained descent. For a corner, bias the side
             * towards the actual goal and make room to round the post. */
            const f32 score=(stairs?256.f+fall:tread?112.f+fall:0.f)+dist*.75f+towards*20.f;
            if (score<=best) continue;
            if (actor_wall(a,w,q[0],q[1],NULL)) break;
            if (tread && !landing_tread(a,w,q,&cap,ux,uy)) continue;
            if (!stairs && !tread) {
                /* Look for an opening, not an endless shuffle along a wall.
                 * Check nav only on shortlisted planar candidates. */
                f32 mid[3]={(p[0]+q[0])*.5f,(p[1]+q[1])*.5f,(p[2]+q[2])*.5f};
                if (!osk_nav_over(mid,NULL) || !osk_nav_over(q,NULL) ||
                    osk_actor_sweep_wall(w,&cap,q,forward,fminf(ACTOR_STEP_HEIGHT,height*.4f),NULL)) continue;
                if (!way) {
                    /* Confirm the corner opens towards the goal. Do not
                     * trade one blocked line for a dead end or a drop. */
                    if (!landing_tread(a,w,q,&cap,ux,uy)) continue;
                    f32 exit[3]={q[0]+forward[0],q[1]+forward[1],q[2]};
                    if (!osk_nav_over(exit,NULL) || osk_nav_blocked(exit) ||
                        !ground_ray(w,exit[0],exit[1],q[2]+10.f,20.f,&hit)) continue;
                }
            }
            memcpy(a->local_way,q,sizeof q);
            best=score;
        }
    }
    if (best>-10000.f) return 1;
    /* Right against a stair lip every diagonal can start inside the
     * obstacle. Walk along the upper rim only if there is a measured
     * descent beyond the end of the obstruction on that side. */
    if (!lip || !down || d<2.f) return 0;
    const f32 fx=ex/d,fy=ey/d,limit=fminf(ACTOR_STEP_HEIGHT,height*.4f);
    for (int side=-1;side<=1;side+=2) {
        const f32 ux=side*fy-.16f*fx,uy=-side*fx-.16f*fy;
        for (int i=1;i<=14;i++) {
            OskRayHit h;
            f32 rim[3]={p[0]+ux*i*8.f,p[1]+uy*i*8.f,p[2]};
            if (!ground_ray(w,rim[0],rim[1],p[2]+5.f,10.f,&h) ||
                (G.nav_ok && osk_nav_blocked(rim))) break;
            if (i<4 || i%2) continue;
            if (actor_wall(a,w,rim[0],rim[1],NULL)) break;
            f32 prev[3]={rim[0],rim[1],rim[2]};
            const f32 out[3]={fx*48.f,fy*48.f,0.f};
            if (osk_actor_sweep_wall(w,&cap,rim,out,limit,NULL)) continue;
            int good=1;
            for (int j=1;j<=6;j++) {
                f32 q[3]={rim[0]+fx*8.f*j,rim[1]+fy*8.f*j,prev[2]};
                if (!ground_ray(w,q[0],q[1],q[2]+3.5f,35.55f,&h)) { good=0; break; }
                q[2]=h.point[2];
                if ((G.nav_ok && osk_nav_blocked(q)) || q[2]<target[2]-16.f ||
                    (prev[2]-q[2]>2.f && osk_actor_descent_blocked(w,&cap,q,prev,limit,NULL))) {
                    good=0;
                    break;
                }
                memcpy(prev,q,sizeof prev);
            }
            if (!good || rim[2]-prev[2]<8.f || !landing_tread(a,w,prev,&cap,fx,fy)) continue;
            memcpy(a->local_way,rim,sizeof rim);
            return 1;
        }
    }
    return 0;
}

static const f32 *landing_way(Actor *a,const OskCollisionWorld *w,const f32 *way,
                              int pursue,int level,f32 d,f32 dt) {
    if (!pursue || !w || a->searching || a->q_still || !ground_mover(a) ||
        (level && d<=a->combat_reach && !a->chase_wall)) {
        a->local_t=a->local_retry=a->stall_age=0.f;
        return way;
    }
    if (a->local_retry>0.f) a->local_retry-=dt;
    const int down=!level && a->combat_target[2]<a->pos[2];
    int resume=0;
    if (a->local_t>0.f) {
        const f32 dx=a->local_way[0]-a->pos[0],dy=a->local_way[1]-a->pos[1];
        const int arrived=dx*dx+dy*dy<4.f*4.f;
        /* A retreat along the same bearing should not cut the corner
         * halfway across the tread. A real change of flank still cancels. */
        const f32 gx=a->local_goal[0]-a->pos[0],gy=a->local_goal[1]-a->pos[1];
        const f32 tx=a->combat_target[0]-a->pos[0],ty=a->combat_target[1]-a->pos[1];
        const int retreat=down && a->local_way[2]<=a->pos[2] && gx*gx+gy*gy>1.f &&
            d*d>gx*gx+gy*gy && gx*tx+gy*ty>.866f*d*hypotf(gx,gy);
        const int changed=fabsf(a->combat_target[2]-a->local_goal[2])>80.f ||
            (!retreat && hypotf(tx-gx,ty-gy)>160.f);
        if (!changed && !arrived && (a->local_t-=dt)>0.f) return a->local_way;
        a->local_t=a->stall_age=0.f;
        a->chase_look=a->chase_idle=0.f;
        /* Recheck the flight from the end of a detour before trying an
         * old route that could lead over its edge. */
        resume=arrived && down && !changed;
        if (!resume) return way;
    }
    if (!resume && (a->local_retry>0.f || a->stall_age<.55f)) return way;
    a->local_retry=1.2f;
    if (!landing_find(a,w,way,down)) return way;
    memcpy(a->local_goal,a->combat_target,sizeof a->local_goal);
    a->local_t=1.85f;
    a->chase_hold=a->chase_idle=a->chase_blind=a->stall_age=0.f;
    return a->local_way;
}
