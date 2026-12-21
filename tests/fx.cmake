# T-PARTICLES runtime on a synthetic OSPS payload (validation, candidates, simulation, budget, A/B switch, determinism).
osk_add_test(test_fx_particles fx_particles_test.cpp LIBS osk_fx osk_world osk_asset osk_platform osk_core)
osk_add_test(test_efsh_look efsh_look_test.c LIBS osk_fx osk_core)
