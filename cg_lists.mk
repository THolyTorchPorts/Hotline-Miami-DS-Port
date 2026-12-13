CG_ARM := gm_draw gm_collide gm_wq plat_nds gm_builtins gm_core gm_perf_native
CG_O3 := gm_draw gm_collide gm_wq gm_raster gm_perf_native
CG_ITCM_LIBGCC := _arm_addsubsf3 _arm_muldivsf3 _arm_cmpsf2 _arm_fixsfsi _arm_fixunssfsi _divsi3 _udivsi3
CG_ITCM_gm_core := gm_var_get gm_var_slot gm_first gm_find_id
CG_ITCM_gm_collide := bbox_cached g_query_f shapes_collide
CG_ITCM_gm_draw := gm_emit_op_
CG_ITCM_plat_nds := tex_lookup
