"""GML -> C transpiler for the HM DS port.

Generates C source implementing every object event, script and room/instance
creation code of a GameMaker Studio 1.4 project, targeting the small runtime in
runtime/ (gm.h).
"""
import os, sys, re, pickle, collections
sys.path.insert(0, os.path.dirname(__file__))
from gmxload import Project
from gmlparse import parse, ParseError

# ----------------------------------------------------------------------------
# Builtin knowledge
# ----------------------------------------------------------------------------

# builtin instance variables: name -> (ctype, accessor kind)
#   'f' plain float field, 'i' int field, 's' needs setter, 'ro' read-only computed
BUILTIN_IVARS = {
    'x': 'f', 'y': 'f', 'xprevious': 'f', 'yprevious': 'f', 'xstart': 'f', 'ystart': 'f',
    'hspeed': 's', 'vspeed': 's', 'speed': 's', 'direction': 's', 'friction': 'f', 'gravity': 'f',
    'gravity_direction': 'f', 'image_index': 'f', 'image_speed': 'f', 'image_xscale': 'f',
    'image_yscale': 'f', 'image_angle': 'f', 'image_alpha': 'f', 'image_blend': 'i',
    'sprite_index': 'i', 'mask_index': 'i', 'depth': 's', 'visible': 'i', 'solid': 'i',
    'persistent': 'i', 'path_index': 'i', 'path_position': 'f', 'path_speed': 'f',
    'path_scale': 'f', 'path_orientation': 'f', 'path_endaction': 'i',
    'object_index': 'ro', 'id': 'ro', 'image_number': 'ro', 'sprite_width': 'ro',
    'sprite_height': 'ro', 'sprite_xoffset': 'ro', 'sprite_yoffset': 'ro',
    'bbox_left': 'ro', 'bbox_right': 'ro', 'bbox_top': 'ro', 'bbox_bottom': 'ro',
    'alarm': 'arr',
}
BV_LIST = sorted(BUILTIN_IVARS)
BV_ID = {n: i for i, n in enumerate(BV_LIST)}

# builtin globals: name -> (kind) ; arr = per-view array
BUILTIN_GVARS = {
    'room': 's', 'room_width': 'ro', 'room_height': 'ro', 'room_persistent': 's',
    'room_first': 'ro', 'room_last': 'ro', 'room_speed': 's', 'room_caption': 's',
    'view_xview': 'arr', 'view_yview': 'arr', 'view_wview': 'arr', 'view_hview': 'arr',
    'view_angle': 'arr', 'view_visible': 'arr', 'view_wport': 'arr', 'view_hport': 'arr',
    'view_xport': 'arr', 'view_yport': 'arr', 'view_object': 'arr', 'view_hborder': 'arr',
    'view_vborder': 'arr', 'view_hspeed': 'arr', 'view_vspeed': 'arr',
    'view_enabled': 's', 'view_current': 'ro',
    'mouse_x': 'ro', 'mouse_y': 'ro', 'mouse_button': 's', 'mouse_lastbutton': 's',
    'current_time': 'ro', 'current_year': 'ro', 'current_month': 'ro', 'current_day': 'ro',
    'current_weekday': 'ro', 'current_hour': 'ro', 'current_minute': 'ro', 'current_second': 'ro',
    'keyboard_lastkey': 's', 'keyboard_key': 's', 'keyboard_lastchar': 's', 'keyboard_string': 's',
    'working_directory': 'ro', 'program_directory': 'ro', 'temp_directory': 'ro',
    'background_showcolor': 's', 'background_color': 's', 'background_colour': 's',
    'instance_count': 'ro', 'fps': 'ro', 'fps_real': 'ro', 'argument_count': 'special',
    'os_type': 'ro', 'score': 's', 'lives': 's', 'health': 's', 'delta_time': 'ro',
    'display_aa': 'ro', 'game_id': 'ro', 'secure_mode': 'ro',
}
BG_LIST = sorted(BUILTIN_GVARS)
BG_ID = {n: i for i, n in enumerate(BG_LIST)}

COLORS = {
    'c_aqua': 0xFFFF00, 'c_black': 0x000000, 'c_blue': 0xFF0000, 'c_dkgray': 0x404040,
    'c_fuchsia': 0xFF00FF, 'c_gray': 0x808080, 'c_green': 0x008000, 'c_lime': 0x00FF00,
    'c_ltgray': 0xC0C0C0, 'c_maroon': 0x000080, 'c_navy': 0x800000, 'c_olive': 0x008080,
    'c_orange': 0x40A0FF, 'c_purple': 0x800080, 'c_red': 0x0000FF, 'c_silver': 0xC0C0C0,
    'c_teal': 0x808000, 'c_white': 0xFFFFFF, 'c_yellow': 0x00FFFF,
}
CONSTANTS = dict(COLORS)
CONSTANTS.update({
    'true': 1, 'false': 0, 'pi': 3.14159265358979, 'noone': -4, 'all': -3, 'self': -1, 'other': -2,
    'global': -5, 'local': -7,
    'fa_left': 0, 'fa_center': 1, 'fa_right': 2, 'fa_top': 0, 'fa_middle': 1, 'fa_bottom': 2,
    'bm_normal': 0, 'bm_add': 1, 'bm_max': 2, 'bm_subtract': 3,
    'bm_zero': 1, 'bm_one': 2, 'bm_src_color': 3, 'bm_inv_src_color': 4, 'bm_src_alpha': 5,
    'bm_inv_src_alpha': 6, 'bm_dest_alpha': 7, 'bm_inv_dest_alpha': 8, 'bm_dest_color': 9,
    'bm_inv_dest_color': 10, 'bm_src_alpha_sat': 11,
    'ev_create': 0, 'ev_destroy': 1, 'ev_alarm': 2, 'ev_step': 3, 'ev_collision': 4,
    'ev_keyboard': 5, 'ev_mouse': 6, 'ev_other': 7, 'ev_draw': 8, 'ev_keypress': 9,
    'ev_keyrelease': 10, 'ev_trigger': 11,
    'ev_left_button': 0, 'ev_right_button': 1, 'ev_middle_button': 2, 'ev_no_button': 3,
    'ev_left_press': 4, 'ev_right_press': 5, 'ev_middle_press': 6, 'ev_left_release': 7,
    'ev_right_release': 8, 'ev_middle_release': 9, 'ev_mouse_enter': 10, 'ev_mouse_leave': 11,
    'ev_global_left_button': 50, 'ev_global_right_button': 51, 'ev_global_middle_button': 52,
    'ev_global_left_press': 53, 'ev_global_right_press': 54, 'ev_global_middle_press': 55,
    'ev_global_left_release': 56, 'ev_global_right_release': 57, 'ev_global_middle_release': 58,
    'ev_outside': 0, 'ev_boundary': 1, 'ev_game_start': 2, 'ev_game_end': 3, 'ev_room_start': 4,
    'ev_room_end': 5, 'ev_no_more_lives': 6, 'ev_animation_end': 7, 'ev_end_of_path': 8,
    'ev_no_more_health': 9, 'ev_user0': 10, 'ev_user1': 11, 'ev_user2': 12, 'ev_user3': 13,
    'ev_step_normal': 0, 'ev_step_begin': 1, 'ev_step_end': 2,
    'mb_any': -1, 'mb_none': 0, 'mb_left': 1, 'mb_right': 2, 'mb_middle': 3,
    'vk_nokey': 0, 'vk_anykey': 1, 'vk_backspace': 8, 'vk_tab': 9, 'vk_return': 13, 'vk_enter': 13,
    'vk_shift': 16, 'vk_control': 17, 'vk_alt': 18, 'vk_pause': 19, 'vk_escape': 27, 'vk_space': 32,
    'vk_pageup': 33, 'vk_pagedown': 34, 'vk_end': 35, 'vk_home': 36, 'vk_left': 37, 'vk_up': 38,
    'vk_right': 39, 'vk_down': 40, 'vk_insert': 45, 'vk_delete': 46, 'vk_f1': 112, 'vk_f2': 113,
    'vk_f3': 114, 'vk_f4': 115, 'vk_f5': 116, 'vk_f6': 117, 'vk_f7': 118, 'vk_f8': 119,
    'vk_f9': 120, 'vk_f10': 121, 'vk_f11': 122, 'vk_f12': 123, 'vk_lshift': 160, 'vk_rshift': 161,
    'vk_lcontrol': 162, 'vk_rcontrol': 163,
    'dll_cdecl': 0, 'dll_stdcall': 1, 'ty_real': 0, 'ty_string': 1,
    'pr_pointlist': 1, 'pr_linelist': 2, 'pr_linestrip': 3, 'pr_trianglelist': 4,
    'pr_trianglestrip': 5, 'pr_trianglefan': 6,
    'path_action_stop': 0, 'path_action_restart': 1, 'path_action_continue': 2, 'path_action_reverse': 3,
    'os_windows': 0, 'c_cursor': 0xFFFFFF, 'bm_cursor': 0,
})

# typed fast builtins: name -> (ret, [param types], needs_self)
# 'r' = gmreal, 'v' = Value, '-' = void ; needs_self passes (self) first
TYPED = {
    'random': ('r', ['r'], False), 'lengthdir_x': ('r', ['r', 'r'], False),
    'lengthdir_y': ('r', ['r', 'r'], False), 'point_direction': ('r', ['r'] * 4, False),
    'point_distance': ('r', ['r'] * 4, False), 'floor': ('r', ['r'], False),
    'abs': ('r', ['r'], False), 'round': ('r', ['r'], False), 'ceil': ('r', ['r'], False),
    'sign': ('r', ['r'], False), 'frac': ('r', ['r'], False), 'sqr': ('r', ['r'], False),
    'sqrt': ('r', ['r'], False), 'sin': ('r', ['r'], False), 'cos': ('r', ['r'], False),
    'clamp': ('r', ['r', 'r', 'r'], False), 'merge_color': ('r', ['r', 'r', 'r'], False),
    'make_color_hsv': ('r', ['r', 'r', 'r'], False), 'make_color_rgb': ('r', ['r', 'r', 'r'], False),
    'place_meeting': ('r', ['r', 'r', 'r'], True), 'place_free': ('r', ['r', 'r'], True),
    'instance_exists': ('r', ['r'], False), 'instance_number': ('r', ['r'], False),
    'instance_create': ('r', ['r', 'r', 'r'], True),
    'move_contact_solid': ('-', ['r', 'r'], True), 'move_outside_solid': ('-', ['r', 'r'], True),
    'draw_sprite_ext': ('-', ['r'] * 9, False), 'draw_sprite': ('-', ['r'] * 4, True),
    'draw_set_color': ('-', ['r'], False), 'draw_set_colour': ('-', ['r'], False),
    'draw_set_alpha': ('-', ['r'], False), 'draw_set_blend_mode': ('-', ['r'], False),
    'draw_rectangle': ('-', ['r'] * 5, False), 'draw_rectangle_color': ('-', ['r'] * 9, False),
    'draw_circle_color': ('-', ['r'] * 6, False), 'draw_circle': ('-', ['r'] * 4, False),
    'audio_play_sound': ('r', ['r', 'r', 'r'], False), 'audio_is_playing': ('r', ['r'], False),
    'audio_stop_sound': ('-', ['r'], False), 'irandom': ('r', ['r'], False),
    'random_range': ('r', ['r', 'r'], False), 'min': ('r', ['r', 'r'], False),
    'max': ('r', ['r', 'r'], False), 'degtorad': ('r', ['r'], False), 'radtodeg': ('r', ['r'], False),
    'arctan2': ('r', ['r', 'r'], False), 'power': ('r', ['r', 'r'], False),
    'keyboard_check_direct': ('r', ['r'], False), 'keyboard_check': ('r', ['r'], False),
    'keyboard_check_pressed': ('r', ['r'], False), 'mouse_check_button': ('r', ['r'], False),
    'mouse_check_button_pressed': ('r', ['r'], False),
    'tan': ('r', ['r'], False), 'exp': ('r', ['r'], False), 'ln': ('r', ['r'], False),
}


# ----------------------------------------------------------------------------
# draw-event purity: a draw event is "pure" when it has no effect on game state other than drawing to the
# screen (no instance/global variable writes, no surface writes, no script calls, no instance creation...).
# The runtime may skip pure draw events of off-screen instances and runs impure ones at the logic rate.
PURE_CALL_PREFIXES = (
    'F_draw_', 'B_draw_', 'F_random', 'F_irandom', 'F_lengthdir', 'F_point_', 'F_merge_color', 'F_make_color',
    'F_floor', 'F_ceil', 'F_abs', 'F_round', 'F_sign', 'F_frac', 'F_sqr', 'F_sqrt', 'F_sin', 'F_cos', 'F_tan',
    'F_min', 'F_max', 'F_clamp', 'F_degtorad', 'F_radtodeg', 'F_arctan2', 'F_power', 'F_exp', 'F_ln',
    'F_keyboard_check', 'F_mouse_check', 'F_instance_exists', 'F_instance_number', 'F_place_meeting', 'F_place_free',
    'B_d3d_set_fog', 'B_texture_set_interpolation', 'B_string', 'B_sprite_get_', 'B_colour_get', 'B_color_get',
    'B_choose', 'B_real', 'B_ord', 'B_chr', 'B_floor', 'B_point_', 'B_lengthdir', 'B_abs', 'B_max', 'B_min',
    'B_surface_exists', 'B_random', 'B_irandom', 'B_d3d_set_projection_ortho', 'B_d3d_transform_set_identity',
    'B_merge_colour', 'B_make_colour', 'B_sprite_exists', 'B_display_get', 'B_window_get', 'B_view_', 'B_font_', 'B_variable_local_exists',
)
PURE_HELPERS = {
    'R', 'VR', 'VGET', 'gm_inst', 'gm_div', 'gm_idiv', 'gm_mod', 'gm_round', 'gm_iround', 'FGT', 'FLT', 'FGE', 'FLE',
    'FKEY', 'REQ', 'TRUTHV', 'with_mark', 'with_reset', 'with_begin', 'with_next', 'with_end', 'v_add', 'v_eq',
    'v_cmp', 'v_str', 'v_strz', 'arr_get', 'arr_len', 'ds_list_get', 'ds_map_get', 'ds_grid_get', 'gm_bv_get', 'gm_gvar_r',
    'gm_gvar_get', 'gm_argget', 'SLIT', 'gm_real_to_string', 'floorf', 'ceilf', 'sqrtf', 'fabsf', 'gm_alarm_get',
    'gm_vidx', 'v_isstr', 'v_isarr', 'v_cstr', 'gm_first', 'gm_find_id', 'GM_DRAWING',
    'if', 'while', 'for', 'switch', 'return', 'sizeof', 'Value', 'gmreal', 'int32_t', 'uint32_t', 'int', 'float',
}
_re_call = re.compile(r'\b([A-Za-z_]\w*)\s*\(')
_re_field_store = re.compile(r'(->\w+|\bG\[\d+\]|\bGV_\w+\s*\[[^\]]*\])\s*(\+\+|--|[-+*/|&^%]?=(?!=))')
_re_pre_incdec = re.compile(r'(\+\+|--)\s*[A-Za-z_][\w\[\]]*\s*->')

def draw_fn_purity(text, pure_fns=()):
    """returns (pure, reason); calls to functions in pure_fns (e.g. inherited pure draw events) are allowed"""
    body = text.split('GM_FN_ENTER;', 1)[-1].split('__ret: ;', 1)[0]
    for m in _re_call.finditer(body):
        n = m.group(1)
        if n in PURE_HELPERS or n.startswith(PURE_CALL_PREFIXES) or n in pure_fns:
            continue
        if n == 'VSET':
            # VSET(&L_x, ...) writes a local only
            if body[m.end():m.end() + 3] == '&L_':
                continue
            return False, 'VSET'
        return False, n
    if _re_field_store.search(body) or _re_pre_incdec.search(body):
        return False, 'store'
    return True, ''

# scripts replaced by runtime implementations (runtime/gm_collide.c)
NATIVE_SCRIPTS = {'scrCollisionLineExt': 'N_scrCollisionLineExt', 'sleep': 'N_sleep',
                  # PERF agent v0.7 (runtime/gm_perf_native.c): per-enemy-per-step helpers
                  'scrMoveSolidOn': 'N_scrMoveSolidOn', 'scrMoveSolidOff': 'N_scrMoveSolidOff',
                  'scrInstanceNearest': 'N_scrInstanceNearest',
                  # PERF-LOGIC v0.9 (runtime/gm_collide.c): enemy line of sight, every searching enemy every step
                  'scrLook': 'N_scrLook'}

# DS source patches, applied to the GML text before compiling: (target, old, new).
# target = 'scr:<script>' or 'obj:<object>:<type>:<num>' (code actions of that event). Every `old` must occur
# exactly once in the target (checked) so that a changed source fails loudly instead of silently not patching.
DS_PATCHES = [
    # v0.5 #15: main menu = START GAME + CONTINUE only (no leaderboards / options / exit)
    # v0.8 (user): START GAME / CONTINUE / CHAPTER SELECT. CONTINUE = start the furthest unlocked chapter from its
    # story start (objLevelSelect auto-selects it, global.dscontinue); CHAPTER SELECT = the original level select.
    ('scr:scrInitMainMenu', 'alt[2] = "LEADERBOARDS";\nalt[3] = "OPTIONS";\nalt[4] = "EXIT GAME";\nselectionMax = 4;',
     'alt[1] = "CONTINUE";\nalt[2] = "CHAPTER SELECT";\nselectionMax = 2;'),
    ('obj:objTitleUpdated:9:13', '     if select = 2 {\n        fade = 1;\n     }', '     if select = 2 {\n        fade = 1;\n        scrInitScore()\n     }'),
    ('scr:scrMainMenuSelections', 'if (select == 1 && level == 0) {\n    room = rmLevelSelect;',
     'if (select == 1 && level == 0) {\n    global.dscontinue = 1;\n    room = rmLevelSelect;'),
    ('scr:scrMainMenuSelections', 'if (select == 2 && level == 0) {\n    room = rmLeaderboards;',
     'if (select == 2 && level == 0) {\n    global.dscontinue = 0;\n    room = rmLevelSelect;'),
    ('obj:objLevelSelect:3:0', 'scrXboxLevelSelect(); if (wait > 0) {wait -= 1;}',
     'scrXboxLevelSelect(); if (wait > 0) {wait -= 1;}\n'
     'if global.dscontinue = 1 and fade = 0 {\nglobal.dscontinue = 0\ndsc = 0\ni = 0\n'
     'repeat (20) {if global.levels[i] = 1 dsc = i\ni += 1}\n'
     'select = dsc\nsprite_index = level[select]\nstate = 1\nintro = 1\nevent_perform(ev_mouse,ev_global_left_press)\n}'),
    #   ... and Esc/B on the top menu level no longer quits the game (EXIT GAME path)
    ('obj:objTitleUpdated:9:27', '        file_delete(working_directory+"\\skip"); \n        fade=1;\n        select=4;\n', ''),
    # v0.5 #7: camera froze after an execution: objEffector captured vlastx in its step and restored the view to it
    # in its draw. A player re-created by an execution comes after the effector in the instance list, so its camera
    # update was undone every frame. Remove only the screen-shake offset instead (order independent).
    ('obj:objEffector:3:0',
     'if global.shake>0 {\nglobal.shake-=0.5\nif global.xbox=1 setrumble(0,0,global.shake*(1/15)*65535)\n'
     'view_xview[0]+=-global.shake*0.33+random(global.shake*0.66)\nview_yview[0]+=-global.shake*0.33+random(global.shake*0.66)\n}',
     'dsshakex=0\ndsshakey=0\nif global.shake>0 {\nglobal.shake-=0.5\nif global.xbox=1 setrumble(0,0,global.shake*(1/15)*65535)\n'
     'dsshakex=-global.shake*0.33+random(global.shake*0.66)\ndsshakey=-global.shake*0.33+random(global.shake*0.66)\n'
     'view_xview[0]+=dsshakex\nview_yview[0]+=dsshakey\n}'),
    ('obj:objEffector:8:0', 'if instance_exists(objPlayerMouse) {\nview_xview[0]=vlastx\nview_yview[0]=vlasty\n}',
     'if instance_exists(objPlayerMouse) {\nview_xview[0]-=dsshakex\nview_yview[0]-=dsshakey\ndsshakex=0\ndsshakey=0\n}'),
    # v0.5 #12: the room fade and the persistent player walking through a floor change are drawn in screen space
    # after scrScoreDrawStory's ortho projection: on the DS that is routed to the bottom (HUD) screen. Keep them
    # on the game screen.
    ('obj:objEffector:8:0', '\nif fade=0 {\nif amount<180 {', '\nds_world_begin()\nif fade=0 {\nif amount<180 {'),
    ('obj:objEffector:8:0', '\nscrDrawPlayer()\n', '\nscrDrawPlayer()\nds_world_end()\n'),
    # v0.7 content: no "end of demo" any more (the v0.6 objInterlude -> rmSequence3 -> game_restart patch and the
    # chapter-select clamp were removed): the full original story flow and chapter unlocking apply.
    # v0.6 fonts: on the DS the score-details header text is drawn with whole-pixel glyphs (wider than the
    # stretched layout): the centred PLAY STYLE block goes below the LEVEL / HIGHSCORE columns instead of between
    ('obj:objScoreDetails:3:0', 'draw_text((room_width/2)+1,22,', 'draw_text((room_width/2)+1,50,'),
    ('obj:objScoreDetails:3:0', 'draw_text((room_width/2),22,', 'draw_text((room_width/2),50,'),
] + [('scr:scrGetMessage', 'my_id.%s="%s"' % (k, o), 'my_id.%s="%s"' % (k, n)) for k, o, n in [
    # v0.6 content: tutorial prompts name the DSi controls (D-pad move, stylus aim, R attack / finish a downed
    # enemy, L pick up / throw / interact, A next line, START pause)
    ('line1[2]', 'Press the left mouse button', 'Press R'),
    ('line1[4]', 'To do this you press space.', 'Press R on him to do this.'),
    ('line1[5]', 'Left mouse button to punch!', 'R to punch!'),
    ('line2[5]', 'Space to finish!', 'R on the floor to finish!'),
    ('line1[2]', 'Press the right mouse button', 'Press L'),
    ('line1[3]', 'Then you press the left', 'Then you press R'),
    ('line2[3]', 'mouse button to swing it!', 'to swing it!'),
    ('line1[5]', 'Right mouse to pick up!', 'L to pick up!'),
    ('line2[5]', 'Left mouse to swing it!', 'R to swing it!'),
    ('line1[3]', 'Just press the right mouse', 'Just press L,'),
    ('line2[3]', 'button, can you handle that?', 'can you handle that?'),
    ('line1[4]', 'Use the shift button to look ', 'Tap the LOOK button to look'),   # v0.7 ui: LOOK toggle (bottom screen)
    ('line1[6]', 'You can press the scroll', 'Aim with the stylus to'),
    ('line2[6]', 'wheel to lock on to enemies.', 'target enemies on screen.'),
    ('line1[8]', 'Right mouse button to grab!', 'L to grab!'),
    ('line2[8]', 'Shift to look!', 'Tap LOOK to look!'),
    ('line1[9]', 'Left mouse button to shoot!', 'R to shoot!'),
    ('line2[9]', 'Scroll wheel to lock on!', 'Stylus to aim!'),
    ('line1[3]', 'By pressing your right', 'By pressing L while'),
    ('line2[3]', 'mouse button.', 'holding it.'),
]] + [
    ('scr:scrGetMessage', 'my_id.line2[1]="your "+upkey+leftkey+downkey+rightkey+"-keys and MOUSE."',
     'my_id.line2[1]="the D-PAD and the STYLUS."'),
] + [
    # v0.7 LEVELS-B: objEffectorHouse (every apartment / story room) draws its room fade, the persistent player
    # (scrDrawPlayer) and the TV-static "brus" glitch in screen space after an ortho projection -> on the DS they
    # were routed to the bottom HUD screen (static noise over the dialogue, rmSequence12c hallucination). Keep
    # them on the game screen like objEffector's (v0.5 #12). Dialogue / level title stay on the bottom screen.
    ('obj:objEffectorHouse:8:0', '\nif fade=0 {\nif amount<180 {', '\nds_world_begin()\nif fade=0 {\nif amount<180 {'),
    ('obj:objEffectorHouse:8:0', '\nscrDrawPlayer()\n', '\nscrDrawPlayer()\nds_world_end()\n'),
    ('obj:objEffectorHouse:8:0', 'draw_sprite_tiled(sprNoise,global.dir*0.5,0,0)\ndraw_set_color(c_black)\n'
     'draw_rectangle(0,0,view_wview[0],blackx,0)\ndraw_rectangle(0,view_hview[0],view_wview[0],view_hview[0]-blackx*1.5,0)\n}',
     'ds_world_begin()\ndraw_sprite_tiled(sprNoise,global.dir*0.5,0,0)\ndraw_set_color(c_black)\n'
     'draw_rectangle(0,0,view_wview[0],blackx,0)\ndraw_rectangle(0,view_hview[0],view_wview[0],view_hview[0]-blackx*1.5,0)\n'
     'ds_world_end()\n}'),
] + [
    # v0.8 BUGFIX: screen-space overlays (ortho / Draw GUI) that belong on the TOP screen (ds_top_begin/end keeps the
    # stretch-to-screen mapping but never routes to the bottom HUD): objCheckpoint "STAGE CLEAR" banner (was on the
    # bottom screen, garbled over the location text); objDizzy (rmHospitalTopFloor/Entrance) additive glow + static
    # noise and objEffectorHospital's fade rects (dialogue stays on the bottom screen).
    ('obj:objCheckpoint:8:0', 'd3d_set_projection_ortho(0,0,view_wview[0],view_hview[0],0)\ni=0',
     'd3d_set_projection_ortho(0,0,view_wview[0],view_hview[0],0)\nds_top_begin()\ni=0'),
    ('obj:objCheckpoint:8:0', '\ndir+=8', '\ndir+=8\nds_top_end()'),
    # ... and drawn 2x (the DS shows the world 1:1, so the 480x270-stretched 10pt banner was ~8px high): every
    # draw_text_transformed scale, the letter advance, the centring and the extrusion step use dsk
    ('obj:objCheckpoint:8:0', 'start_x=view_wview[0]/2-string_width(text)*0.5\n',
     'dsk=2\nstart_x=view_wview[0]/2-string_width(text)*0.5*dsk\n'),
    ('obj:objCheckpoint:8:0', 'start_x+=string_width(letter)', 'start_x+=string_width(letter)*dsk'),
] + [('obj:objCheckpoint:8:0', 'draw_text_transformed(%s,letter,1,1,0)' % a, 'draw_text_transformed(%s,letter,dsk,dsk,0)' % b)
     for a, b in [
    ('start_x,view_hview[0]*0.5-ii*0.35-1', 'start_x,view_hview[0]*0.5-ii*0.35*dsk-dsk'),
    ('start_x,view_hview[0]*0.5-ii*0.35+1', 'start_x,view_hview[0]*0.5-ii*0.35*dsk+dsk'),
    ('start_x+1,view_hview[0]*0.5-ii*0.35', 'start_x+dsk,view_hview[0]*0.5-ii*0.35*dsk'),
    ('start_x-1,view_hview[0]*0.5-ii*0.35', 'start_x-dsk,view_hview[0]*0.5-ii*0.35*dsk'),
    ('start_x,view_hview[0]*0.5-ii*0.35', 'start_x,view_hview[0]*0.5-ii*0.35*dsk'),
]] + [
    # metro / alley HUD hints (scrScoreDrawStory finishstring) name the DS controls
    ('scr:scrScoreDrawStory', '\n        else finishstring = "[SHIFT] TO AIM"\n        if instance_exists(objWeapon)',
     '\n        else finishstring = "[LOOK] TO AIM"\n        if instance_exists(objWeapon)'),
    ('scr:scrScoreDrawStory', '                else finishstring = "[SHIFT] TO AIM"', '                else finishstring = "[LOOK] TO AIM"'),
    ('scr:scrScoreDrawStory', '"[RIGHT MOUSE] TO TAKE WEAPON"', '"[L] TO TAKE WEAPON"'),
    ('scr:scrScoreDrawStory', '"[RIGHT MOUSE] TO THROW WEAPON"', '"[L] TO THROW WEAPON"'),
    ('scr:scrScoreDrawStory', '"[SPACE] FOR GROUND KILLS"', '"[R] FOR GROUND KILLS"'),
    ('obj:objDizzy:8:64', 'draw_set_blend_mode(bm_add)\ndraw_circle_color(view_wport/2',
     'ds_top_begin()\ndraw_set_blend_mode(bm_add)\ndraw_circle_color(view_wport/2'),
    ('obj:objDizzy:8:64', 'draw_set_blend_mode(bm_normal)\nwith objEffectorHospital {',
     'draw_set_blend_mode(bm_normal)\nds_top_end()\nwith objEffectorHospital {'),
    ('obj:objDizzy:8:64', '\nif fade=0 {\nif amount<180 {\namount+=5-start*4',
     '\nds_top_begin()\nif fade=0 {\nif amount<180 {\namount+=5-start*4'),
    ('obj:objDizzy:8:64', '\ncoldir+=1\nif show_date=1 {', '\nds_top_end()\ncoldir+=1\nif show_date=1 {'),
    # v1.9 SPIKES: scrChase / scrDogChase run `while !place_free(myx,myy) {random walk}` whose result (myx, myy) is never used afterwards; the loop only burns
    # place_free calls (37 us each on melonDS, 1241-1442 iterations measured = 46-51 ms in ONE step when the player stands where a 2x-scaled enemy does not fit).
    # Capped at 40 iterations (identical behaviour and random stream whenever the walk ends sooner; only the random() stream after a capped walk differs).
    ('scr:scrChase', 'var myx,myy;', 'var myx,myy,chasen;\nchasen = 0;'),
    ('scr:scrChase', 'while !place_free(myx,myy) {myx+=-2+random(4) myy+=-2+random(4)}', 'while !place_free(myx,myy) and chasen < 40 {myx+=-2+random(4) myy+=-2+random(4) chasen+=1}'),
    ('scr:scrDogChase', 'var myx,myy;', 'var myx,myy,chasen;\nchasen = 0;'),
    ('scr:scrDogChase', 'while !place_free(myx,myy) {myx+=-2+random(4) myy+=-2+random(4)}', 'while !place_free(myx,myy) and chasen < 40 {myx+=-2+random(4) myy+=-2+random(4) chasen+=1}'),
    # v2.5 AUDIT: rmCredits ran at 5.9 fps / 23 logic steps per second in melonDS (objCredits step = 65 ms: two 3x-room-size surfaces
    # (1440x810) copied into each other with a 1.02 zoom every step = the glow trail behind the objSpread sparks). The sparks are now
    # drawn straight into a room-sized surf2 (same additive tint in the draw event), the zoom-feedback surface surf3 is not used.
    ('obj:objCredits:3:0', 'global.surf2=surface_create(room_width*3,room_height*3)', 'global.surf2=surface_create(room_width,room_height)'),
    ('obj:objCredits:3:0', 'global.surf3=surface_create(room_width*3,room_height*3)', 'global.surf3=surface_create(16,16)'),
    ('obj:objCredits:3:0',
     'surface_set_target(global.surf3)\ndraw_surface_ext(global.surf2,0,0,1,1,0,c_white,0.998)\nsurface_reset_target()\nsurface_set_target(global.surf2)\n'
     'draw_clear_alpha(c_black,0.1)\ntexture_set_interpolation(true)\n'
     'with objSpread draw_sprite_ext(sprite_index,image_index,x*3,y*3,image_xscale*3,image_yscale*3,image_angle,merge_color(c_white,c_yellow,random(1)),image_alpha)\n'
     'draw_set_blend_mode(bm_add)\ndraw_surface_ext(global.surf3,-1200*0.01,-768*0.01,1.02,1.02,0,c_white,1)\ntexture_set_interpolation(false)\n'
     'draw_set_blend_mode(bm_normal)\nsurface_reset_target()',
     'surface_set_target(global.surf2)\ndraw_clear_alpha(c_black,0.1)\n'
     'with objSpread draw_sprite_ext(sprite_index,image_index,x,y,image_xscale,image_yscale,image_angle,merge_color(c_white,c_yellow,random(1)),image_alpha)\n'
     'surface_reset_target()'),
    ('obj:objCredits:8:0', 'draw_surface_ext(global.surf2,0,0,1/3,1/3,0,', 'draw_surface_ext(global.surf2,0,0,1,1,0,'),
]


def apply_ds_patches(p):
    for target, old, new in DS_PATCHES:
        parts = target.split(':')
        if parts[0] == 'scr':
            txt = p.scripts[parts[1]]
            if txt.count(old) != 1:
                raise SystemExit('DS patch %s: expected 1 match, found %d: %r' % (target, txt.count(old), old[:60]))
            p.scripts[parts[1]] = txt.replace(old, new)
            continue
        oname, et, en = parts[1], int(parts[2]), parts[3]
        hits = 0
        for e in p.objects[oname]['events']:
            if e['type'] != et or str(e['num'] if et != 4 else e['ename']) != en:
                continue
            for a in e['actions']:
                if a['id'] == '603':
                    code = a['args'][0][1]
                    c = code.count(old)
                    if c:
                        hits += c
                        a['args'][0] = (a['args'][0][0], code.replace(old, new)) if isinstance(a['args'][0], tuple) \
                            else [a['args'][0][0], code.replace(old, new)]
        if hits != 1:
            raise SystemExit('DS patch %s: expected 1 match, found %d: %r' % (target, hits, old[:60]))

GENERIC_EXTRA_SELF = set()  # all generic builtins get self/other anyway

def cname(s):
    return re.sub(r'[^A-Za-z0-9_]', '_', s)

def cstr(s):
    """C string literal with byte escapes (input is str, encode cp1252 best-effort)."""
    try:
        b = s.encode('cp1252')
    except UnicodeEncodeError:
        b = s.encode('cp1252', errors='replace')
    out = ['"']
    for ch in b:
        if ch == 0x22: out.append('\\"')
        elif ch == 0x5c: out.append('\\\\')
        elif ch == 10: out.append('\\n')
        elif ch == 13: out.append('\\r')
        elif ch == 9: out.append('\\t')
        elif 32 <= ch < 127 and ch != 0x3f: out.append(chr(ch))
        else: out.append('\\%03o' % ch)
    out.append('"')
    return ''.join(out)

def fnum(v):
    if v == int(v) and abs(v) < 1e9:
        return '%d.0f' % int(v)
    return repr(float(v)) + 'f'

class CodegenError(Exception):
    pass

# ----------------------------------------------------------------------------
# Compiler
# ----------------------------------------------------------------------------

class Compiler:
    def __init__(self, proj):
        self.p = proj
        self.obj_index = {n: i for i, n in enumerate(proj.object_order)}
        self.spr_index = {n: i for i, n in enumerate(proj.sprite_order)}
        self.snd_index = {n: i for i, n in enumerate(proj.sound_order)}
        self.room_index = {n: i for i, n in enumerate(proj.room_order)}
        self.bg_index = {n: i for i, n in enumerate(proj.bg_order)}
        self.font_index = {n: i for i, n in enumerate(proj.font_order)}
        self.scr_index = {n: i for i, n in enumerate(proj.script_names)}
        self.paths = {}
        self.asset_const = {}
        for d in (self.font_index, self.bg_index, self.snd_index, self.spr_index, self.room_index,
                  self.obj_index):
            for n, i in d.items():
                self.asset_const[n] = i
        for n, i in self.scr_index.items():
            self.asset_const.setdefault(n, i)
        self.vars = {}       # user instance var name -> id
        self.gvars = {}      # global var name -> id
        self.globalvars = set()   # names declared by globalvar
        self.strings = {}    # literal -> id
        self.builtins_used = collections.Counter()
        self.funcs = []      # generated C function texts (name, text)
        self.protos = []
        self.cur_obj = None
        self.cur_event = None
        self.scripts_returning = set()
        self.object_children = collections.defaultdict(list)
        for o in proj.objects.values():
            if o['parent']:
                self.object_children[o['parent']].append(o['name'])
        self.warnings = []
        self.events_table = {}   # (obj, type, num/ename) -> c function name

    # --- id helpers
    def var_id(self, name):
        if name not in self.vars:
            self.vars[name] = len(self.vars)
        return self.vars[name]

    def gvar_id(self, name):
        if name not in self.gvars:
            self.gvars[name] = len(self.gvars)
        return self.gvars[name]

    def str_id(self, s):
        if s not in self.strings:
            self.strings[s] = len(self.strings)
        return 'SLIT(%d)' % self.strings[s]

    # ------------------------------------------------------------------
    # function context
    # ------------------------------------------------------------------
    def new_ctx(self, kind, name):
        return dict(kind=kind, name=name, locals=set(), tmp=0, breakstack=[], sw=0, out=[],
                    indent=1, uses_ret=False)

    def tmp(self, ctx, prefix='t'):
        ctx['tmp'] += 1
        return '_%s%d' % (prefix, ctx['tmp'])

    def emit(self, ctx, line):
        ctx['out'].append('    ' * ctx['indent'] + line)

    # collect locals declared with var (function-wide scope in GML)
    def collect_locals(self, node, ctx):
        if isinstance(node, tuple):
            if node and node[0] == 'var':
                for n, _ in node[1]:
                    ctx['locals'].add(n)
            if node and node[0] == 'globalvar':
                for n in node[1]:
                    self.globalvars.add(n)
            for ch in node[1:]:
                self.collect_locals(ch, ctx)
        elif isinstance(node, list):
            for ch in node:
                self.collect_locals(ch, ctx)

    # ------------------------------------------------------------------
    # identifier classification
    # ------------------------------------------------------------------
    def classify(self, name, ctx):
        if name in ctx['locals']:
            return 'local'
        if re.fullmatch(r'argument\d+', name):
            return 'arg'
        if name == 'argument':
            return 'argarr'
        if name in self.globalvars:
            return 'global'
        if name in BUILTIN_IVARS:
            return 'bivar'
        if name in BUILTIN_GVARS:
            return 'bgvar'
        if name in CONSTANTS:
            return 'const'
        if name in self.asset_const:
            return 'asset'
        return 'ivar'

    # ------------------------------------------------------------------
    # expressions: return (type, code) with type 'r' or 'v'
    # ------------------------------------------------------------------
    def R(self, te):
        t, c = te
        if t == 'r': return c
        if t == 'b': return '((%s) ? 1.0f : 0.0f)' % c
        return 'R(%s)' % c

    def V(self, te):
        t, c = te
        if t == 'v': return c
        if t == 'b': return 'VR((%s) ? 1.0f : 0.0f)' % c
        return 'VR(%s)' % c

    def B(self, te):
        t, c = te
        if t == 'b': return c
        if t == 'r': return 'FGT((%s), 0.5f)' % c
        return 'TRUTHV(%s)' % c

    def expr(self, e, ctx):
        k = e[0]
        if k == 'num':
            return ('r', fnum(e[1]))
        if k == 'str':
            return ('v', self.str_id(e[1]))
        if k == 'paren':
            return self.expr(e[1], ctx)
        if k == 'id':
            return self.ident_read(e[1], ctx)
        if k == 'dot':
            return self.dot_read(e, ctx)
        if k == 'index':
            return self.index_read(e, ctx)
        if k == 'call':
            return self.call(e, ctx)
        if k == 'un':
            op = e[1]; a = self.expr(e[2], ctx)
            if op == '-': return ('r', '(-%s)' % self.R(a))
            if op == '!': return ('b', '(!%s)' % self.B(a))
            if op == '~': return ('r', '((gmreal)(~(int32_t)%s))' % self.R(a))
        if k == 'tern':
            c = self.B(self.expr(e[1], ctx)); a = self.expr(e[2], ctx); b = self.expr(e[3], ctx)
            if a[0] != 'v' and b[0] != 'v':
                return ('r', '(%s ? %s : %s)' % (c, self.R(a), self.R(b)))
            return ('v', '(%s ? %s : %s)' % (c, self.V(a), self.V(b)))
        if k == 'bin':
            return self.binop(e, ctx)
        if k == 'incdec':
            return self.incdec(e, ctx, as_expr=True)
        raise CodegenError('unknown expr %r' % (e,))

    def binop(self, e, ctx):
        op, a, b = e[1], e[2], e[3]
        if op in ('&&', '||'):
            ca = self.B(self.expr(a, ctx)); cb = self.B(self.expr(b, ctx))
            return ('b', '(%s %s %s)' % (ca, op, cb))
        if op == '^^':
            ca = self.B(self.expr(a, ctx)); cb = self.B(self.expr(b, ctx))
            return ('b', '(%s != %s)' % (ca, cb))
        ta = self.expr(a, ctx); tb = self.expr(b, ctx)
        if op == '+':
            if ta[0] != 'v' or tb[0] != 'v':
                return ('r', '(%s + %s)' % (self.R(ta), self.R(tb)))
            return ('v', 'v_add(%s, %s)' % (self.V(ta), self.V(tb)))
        if op in ('-', '*'):
            return ('r', '(%s %s %s)' % (self.R(ta), op, self.R(tb)))
        if op == '/':
            return ('r', 'gm_div(%s, %s)' % (self.R(ta), self.R(tb)))
        if op == 'div':
            return ('r', 'gm_idiv(%s, %s)' % (self.R(ta), self.R(tb)))
        if op == '%':
            return ('r', 'gm_mod(%s, %s)' % (self.R(ta), self.R(tb)))
        if op in ('&', '|', '^', '<<', '>>'):
            return ('r', '((gmreal)((int32_t)(%s) %s (int32_t)(%s)))' % (self.R(ta), op, self.R(tb)))
        if op in ('==', '!='):
            if ta[0] != 'v' or tb[0] != 'v':
                # string literal vs real compare is always false in GM
                c = 'REQ(%s, %s)' % (self.R(ta), self.R(tb))
                if (ta[0] == 'v' and ta[1].startswith('SLIT(')) or (tb[0] == 'v' and tb[1].startswith('SLIT(')):
                    c = 'v_eq(%s, %s)' % (self.V(ta), self.V(tb))
            else:
                c = 'v_eq(%s, %s)' % (self.V(ta), self.V(tb))
            if op == '!=': c = '!' + c
            return ('b', c)
        if op in ('<', '>', '<=', '>='):
            if ta[0] != 'v' or tb[0] != 'v':
                m = {'<': 'FLT', '>': 'FGT', '<=': 'FLE', '>=': 'FGE'}[op]
                return ('b', '%s(%s, %s)' % (m, self.R(ta), self.R(tb)))
            return ('b', '(v_cmp(%s, %s) %s 0)' % (self.V(ta), self.V(tb), op))
        raise CodegenError('binop %s' % op)

    # --- reading identifiers
    def ident_read(self, name, ctx):
        c = self.classify(name, ctx)
        if c == 'local':
            return ('v', 'L_%s' % cname(name))
        if c == 'arg':
            n = int(name[8:])
            return ('v', '(argc > %d ? argv[%d] : VR(0))' % (n, n))
        if c == 'argarr':
            return ('v', 'VR(0)')
        if c == 'global':
            return ('v', 'G[%d]' % self.gvar_id(name))
        if c == 'bivar':
            return self.bivar_read('self', name)
        if c == 'bgvar':
            if name == 'argument_count':
                return ('r', '((gmreal)argc)')
            k = BUILTIN_GVARS[name]
            if k == 'arr':
                return ('r', 'GV_%s[0]' % name)
            if name == 'working_directory' or name in ('program_directory', 'temp_directory', 'room_caption', 'keyboard_string'):
                return ('v', 'gm_gvar_get(%d)' % BG_ID[name])
            return ('r', 'gm_gvar_r(%d)' % BG_ID[name])
        if c == 'const':
            v = CONSTANTS[name]
            if name == 'self': return ('r', '-1.0f')
            if name == 'other': return ('r', '-2.0f')
            return ('r', fnum(float(v)))
        if c == 'asset':
            return ('r', fnum(float(self.asset_const[name])))
        # instance variable on self
        return ('v', 'VGET(self, %d)' % self.var_id(name))

    def bivar_read(self, inst, name):
        k = BUILTIN_IVARS[name]
        if k in ('f', 's'):
            return ('r', '%s->%s' % (inst, name))
        if k == 'i':
            return ('r', '((gmreal)%s->%s)' % (inst, name))
        if k == 'ro':
            if name == 'id': return ('r', '((gmreal)%s->id)' % inst)
            if name == 'object_index': return ('r', '((gmreal)%s->obj)' % inst)
            return ('r', 'gm_bv_get(%s, BV_%s)' % (inst, name))
        if k == 'arr':
            return ('r', '((gmreal)%s->alarm[0])' % inst)
        raise CodegenError(name)

    # target expression of a dot: returns (kind, code)
    #   kind 'self' / 'other' / 'global' / 'inst' (Inst* expression for read) / 'any' (gmreal id)
    def dot_target(self, t, ctx):
        if t[0] == 'id':
            n = t[1]
            if n == 'global': return ('global', None)
            if n == 'self' and n not in ctx['locals']: return ('ptr', 'self')
            if n == 'other' and n not in ctx['locals']: return ('ptr', 'other')
            if n in self.obj_index and self.classify(n, ctx) == 'asset':
                return ('obj', self.obj_index[n])
        te = self.expr(t, ctx)
        return ('any', self.R(te))

    def dot_read(self, e, ctx):
        tk, tc = self.dot_target(e[1], ctx)
        name = e[2]
        if tk == 'global':
            if name in BUILTIN_GVARS:
                return self.ident_read(name, dict(ctx, locals=set()))
            return ('v', 'G[%d]' % self.gvar_id(name))
        if tk == 'ptr':
            inst = tc
        elif tk == 'obj':
            inst = 'gm_first(%d)' % tc
        else:
            inst = 'gm_inst(%s, self, other)' % tc
        if name in BUILTIN_IVARS:
            return self.bivar_read(inst, name)
        return ('v', 'VGET(%s, %d)' % (inst, self.var_id(name)))

    def index_read(self, e, ctx):
        base, idx, acc = e[1], e[2], e[3]
        if acc is not None:
            b = self.V(self.expr(base, ctx))
            if acc == '|':
                return ('v', 'ds_list_get(%s, %s)' % (b, self.R(self.expr(idx[0], ctx))))
            if acc == '?':
                return ('v', 'ds_map_get(%s, %s)' % (b, self.V(self.expr(idx[0], ctx))))
            if acc == '#':
                return ('v', 'ds_grid_get(%s, %s, %s)' % (b, self.R(self.expr(idx[0], ctx)), self.R(self.expr(idx[1], ctx))))
            acc = None
        ri = [self.R(self.expr(i, ctx)) for i in idx]
        if len(ri) == 1:
            i0, i1 = '0', ri[0]
        else:
            i0, i1 = ri[0], ri[1]
        # builtin arrays
        if base[0] == 'id':
            n = base[1]
            c = self.classify(n, ctx)
            if c == 'bivar' and n == 'alarm':
                return ('r', 'gm_alarm_get(self, %s)' % i1)
            if c == 'bgvar' and BUILTIN_GVARS.get(n) == 'arr':
                return ('r', 'GV_%s[gm_vidx(%s)]' % (n, i1))
            if c == 'argarr':
                return ('v', 'gm_argget(argc, argv, %s)' % i1)
        if base[0] == 'dot' and base[2] == 'alarm':
            tk, tc = self.dot_target(base[1], ctx)
            if tk == 'ptr': inst = tc
            elif tk == 'obj': inst = 'gm_first(%d)' % tc
            elif tk == 'global': inst = 'self'
            else: inst = 'gm_inst(%s, self, other)' % tc
            return ('r', 'gm_alarm_get(%s, %s)' % (inst, i1))
        if base[0] == 'dot' and base[2] in BUILTIN_GVARS and BUILTIN_GVARS[base[2]] == 'arr':
            return ('r', 'GV_%s[gm_vidx(%s)]' % (base[2], i1))
        b = self.V(self.expr(base, ctx))
        return ('v', 'arr_get(%s, %s, %s)' % (b, i0, i1))

    # ------------------------------------------------------------------
    # lvalues: produce code to store a value
    # ------------------------------------------------------------------
    def store(self, lv, val_te, ctx, op='='):
        """emit statements to perform lv op= val"""
        k = lv[0]
        if k == 'paren':
            return self.store(lv[1], val_te, ctx, op)
        if k == 'id':
            name = lv[1]
            c = self.classify(name, ctx)
            if c == 'local':
                tgt = 'L_%s' % cname(name)
                self.emit(ctx, '%s = %s;' % (tgt, self.combine(('v', tgt), val_te, op, ctx)))
                return
            if c == 'arg':
                n = int(name[8:])
                self.emit(ctx, 'if (argc > %d) argv[%d] = %s;' % (n, n, self.combine(('v', 'argv[%d]' % n), val_te, op, ctx)))
                return
            if c == 'global':
                g = 'G[%d]' % self.gvar_id(name)
                self.emit(ctx, 'VSET(&%s, %s);' % (g, self.combine(('v', g), val_te, op, ctx)))
                return
            if c == 'bivar':
                self.store_bivar('self', name, val_te, op, ctx)
                return
            if c == 'bgvar':
                cur = self.ident_read(name, ctx)
                if BUILTIN_GVARS[name] == 'arr':
                    self.emit(ctx, 'GV_%s[0] = %s;' % (name, self.R(self.combine_te(cur, val_te, op, ctx))))
                else:
                    self.emit(ctx, 'gm_gvar_set(%d, %s);' % (BG_ID[name], self.V(self.combine_te(cur, val_te, op, ctx))))
                return
            if c in ('const', 'asset'):
                # assignment to a name that shadows asset/constant: treat as instance var
                pass
            vid = self.var_id(name)
            if op == '=':
                self.emit(ctx, 'VSET(VSLOT(self, %d), %s);' % (vid, self.V(val_te)))
            else:
                t = self.tmp(ctx, 'p')
                self.emit(ctx, '{ Value* %s = VSLOT(self, %d); VSET(%s, %s); }' % (t, vid, t, self.combine(('v', '(*%s)' % t), val_te, op, ctx)))
            return
        if k == 'dot':
            tk, tc = self.dot_target(lv[1], ctx)
            name = lv[2]
            if tk == 'global':
                if name in BUILTIN_GVARS:
                    return self.store(('id', name), val_te, dict(ctx, locals=set()), op)
                g = 'G[%d]' % self.gvar_id(name)
                self.emit(ctx, 'VSET(&%s, %s);' % (g, self.combine(('v', g), val_te, op, ctx)))
                return
            if tk == 'ptr':
                if name in BUILTIN_IVARS:
                    self.store_bivar(tc, name, val_te, op, ctx)
                else:
                    vid = self.var_id(name)
                    t = self.tmp(ctx, 'p')
                    self.emit(ctx, '{ Value* %s = VSLOT(%s, %d); VSET(%s, %s); }' % (t, tc, vid, t, self.combine(('v', '(*%s)' % t), val_te, op, ctx)))
                return
            # object or dynamic target: iterate over all targets
            target = ('%d.0f' % tc) if tk == 'obj' else tc
            tv = self.tmp(ctx, 'v')
            if op == '=':
                self.emit(ctx, '{ Value %s = %s;' % (tv, self.V(val_te)))
                ctx['indent'] += 1
                self.emit_target_loop(ctx, target, lambda inst: self.store_simple(inst, name, ('v', tv), ctx))
            else:
                self.emit(ctx, '{ Value %s = %s;' % (tv, self.V(val_te)))
                ctx['indent'] += 1
                self.emit_target_loop(ctx, target, lambda inst: self.store_member(inst, name, ('v', tv), op, ctx))
            ctx['indent'] -= 1
            self.emit(ctx, '}')
            return
        if k == 'index':
            base, idx, acc = lv[1], lv[2], lv[3]
            if acc in ('|', '?', '#'):
                b = self.V(self.expr(base, ctx))
                if acc == '|':
                    i = self.R(self.expr(idx[0], ctx))
                    cur = ('v', 'ds_list_get(%s, %s)' % (b, i))
                    self.emit(ctx, 'ds_list_set(%s, %s, %s);' % (b, i, self.V(self.combine_te(cur, val_te, op, ctx))))
                elif acc == '?':
                    i = self.V(self.expr(idx[0], ctx))
                    cur = ('v', 'ds_map_get(%s, %s)' % (b, i))
                    self.emit(ctx, 'ds_map_set(%s, %s, %s);' % (b, i, self.V(self.combine_te(cur, val_te, op, ctx))))
                else:
                    i = self.R(self.expr(idx[0], ctx)); j = self.R(self.expr(idx[1], ctx))
                    cur = ('v', 'ds_grid_get(%s, %s, %s)' % (b, i, j))
                    self.emit(ctx, 'ds_grid_set(%s, %s, %s, %s);' % (b, i, j, self.V(self.combine_te(cur, val_te, op, ctx))))
                return
            ri = [self.R(self.expr(i, ctx)) for i in idx]
            if len(ri) == 1: i0, i1 = '0', ri[0]
            else: i0, i1 = ri[0], ri[1]
            # builtin arrays
            if base[0] == 'id' and self.classify(base[1], ctx) == 'bivar' and base[1] == 'alarm':
                self.emit_alarm_set('self', i1, val_te, op, ctx)
                return
            if base[0] == 'id' and self.classify(base[1], ctx) == 'bgvar' and BUILTIN_GVARS.get(base[1]) == 'arr':
                t = self.tmp(ctx, 'i')
                self.emit(ctx, '{ int %s = gm_vidx(%s); GV_%s[%s] = %s; }' % (t, i1, base[1], t,
                          self.R(self.combine_te(('r', 'GV_%s[%s]' % (base[1], t)), val_te, op, ctx))))
                return
            if base[0] == 'id' and self.classify(base[1], ctx) == 'argarr':
                self.emit(ctx, 'gm_argset(argc, argv, %s, %s);' % (i1, self.V(val_te)))
                return
            if base[0] == 'dot' and base[2] in BUILTIN_GVARS and BUILTIN_GVARS[base[2]] == 'arr':
                t = self.tmp(ctx, 'i')
                self.emit(ctx, '{ int %s = gm_vidx(%s); GV_%s[%s] = %s; }' % (t, i1, base[2], t,
                          self.R(self.combine_te(('r', 'GV_%s[%s]' % (base[2], t)), val_te, op, ctx))))
                return
            if base[0] == 'dot' and base[2] == 'alarm':
                tk, tc = self.dot_target(base[1], ctx)
                if tk == 'ptr':
                    self.emit_alarm_set(tc, i1, val_te, op, ctx)
                    return
                target = ('%d.0f' % tc) if tk == 'obj' else tc
                tv = self.tmp(ctx, 'v'); ti = self.tmp(ctx, 'i')
                self.emit(ctx, '{ Value %s = %s; gmreal %s = %s;' % (tv, self.V(val_te), ti, i1))
                ctx['indent'] += 1
                self.emit_target_loop(ctx, target, lambda inst: self.emit_alarm_set(inst, ti, ('v', tv), op, ctx))
                ctx['indent'] -= 1
                self.emit(ctx, '}')
                return
            # generic: get slot of the base variable, then array element slot
            slot_code = self.var_slot(base, ctx)
            if slot_code is None:
                self.warnings.append('cannot index-store %r in %s' % (base, ctx['name']))
                return
            if isinstance(slot_code, tuple):
                # multi-target (obj.arr[i] = v)
                target, name = slot_code
                tv = self.tmp(ctx, 'v'); ta = self.tmp(ctx, 'a'); tb = self.tmp(ctx, 'b')
                self.emit(ctx, '{ Value %s = %s; gmreal %s = %s, %s = %s;' % (tv, self.V(val_te), ta, i0, tb, i1))
                ctx['indent'] += 1
                def body(inst):
                    pp = self.tmp(ctx, 'p')
                    self.emit(ctx, '{ Value* %s = arr_slot(VSLOT(%s, %d), %s, %s); VSET(%s, %s); }' % (
                        pp, inst, self.var_id(name), ta, tb, pp, self.combine(('v', '(*%s)' % pp), ('v', tv), op, ctx)))
                self.emit_target_loop(ctx, target, body)
                ctx['indent'] -= 1
                self.emit(ctx, '}')
                return
            pp = self.tmp(ctx, 'p')
            # evaluate value before taking slot (slot could move on realloc)
            tv = self.tmp(ctx, 'v')
            self.emit(ctx, '{ Value %s = %s; Value* %s = arr_slot(%s, %s, %s); VSET(%s, %s); }' % (
                tv, self.V(val_te), pp, slot_code, i0, i1, pp, self.combine(('v', '(*%s)' % pp), ('v', tv), op, ctx)))
            return
        raise CodegenError('bad lvalue %r in %s' % (lv, ctx['name']))

    def var_slot(self, base, ctx):
        """C expression (Value*) of variable slot for array base, or (target, name) for multi."""
        if base[0] == 'paren':
            return self.var_slot(base[1], ctx)
        if base[0] == 'id':
            n = base[1]
            c = self.classify(n, ctx)
            if c == 'local': return '&L_%s' % cname(n)
            if c == 'global': return '&G[%d]' % self.gvar_id(n)
            if c == 'arg':
                return '&argv[%d]' % int(n[8:])
            return 'VSLOT(self, %d)' % self.var_id(n)
        if base[0] == 'dot':
            tk, tc = self.dot_target(base[1], ctx)
            n = base[2]
            if tk == 'global': return '&G[%d]' % self.gvar_id(n)
            if tk == 'ptr': return 'VSLOT(%s, %d)' % (tc, self.var_id(n))
            if tk == 'obj': return ('%d.0f' % tc, n)
            return ('(%s)' % tc, n)
        return None

    def emit_target_loop(self, ctx, target, body):
        it = self.tmp(ctx, 'w')
        self.emit(ctx, '{ WithIt %s; with_begin(&%s, %s, self, other); Inst* _ti;' % (it, it, target))
        ctx['indent'] += 1
        self.emit(ctx, 'while ((_ti = with_next(&%s)) != 0) {' % it)
        ctx['indent'] += 1
        body('_ti')
        ctx['indent'] -= 1
        self.emit(ctx, '}')
        self.emit(ctx, 'with_end(&%s);' % it)
        ctx['indent'] -= 1
        self.emit(ctx, '}')

    def store_simple(self, inst, name, val_te, ctx):
        if name in BUILTIN_IVARS:
            self.store_bivar(inst, name, val_te, '=', ctx)
        else:
            self.emit(ctx, 'VSET(VSLOT(%s, %d), %s);' % (inst, self.var_id(name), self.V(val_te)))

    def store_member(self, inst, name, val_te, op, ctx):
        if name in BUILTIN_IVARS:
            self.store_bivar(inst, name, val_te, op, ctx)
        else:
            t = self.tmp(ctx, 'p')
            self.emit(ctx, '{ Value* %s = VSLOT(%s, %d); VSET(%s, %s); }' % (t, inst, self.var_id(name), t, self.combine(('v', '(*%s)' % t), val_te, op, ctx)))

    def emit_alarm_set(self, inst, idx, val_te, op, ctx):
        cur = ('r', 'gm_alarm_get(%s, %s)' % (inst, idx))
        self.emit(ctx, 'gm_alarm_set(%s, %s, %s);' % (inst, idx, self.R(self.combine_te(cur, val_te, op, ctx))))

    def store_bivar(self, inst, name, val_te, op, ctx):
        k = BUILTIN_IVARS[name]
        cur = self.bivar_read(inst, name)
        newv = self.R(self.combine_te(cur, val_te, op, ctx))
        if k == 'f':
            self.emit(ctx, '%s->%s = %s;' % (inst, name, newv))
        elif k == 'i' and name == 'solid':
            self.emit(ctx, 'gm_set_solid(%s, (int32_t)(%s));' % (inst, newv))
        elif k == 'i':
            self.emit(ctx, '%s->%s = (int32_t)(%s);' % (inst, name, newv))
        elif k == 's':
            self.emit(ctx, 'gm_set_%s(%s, %s);' % (name, inst, newv))
        elif k == 'ro':
            self.emit(ctx, '/* write to read-only %s ignored */ (void)(%s);' % (name, newv))
        elif k == 'arr':
            self.emit_alarm_set(inst, '0', val_te, op, ctx)

    def combine_te(self, cur_te, val_te, op, ctx):
        if op == '=':
            return val_te
        o = op[0]
        if o == '+':
            if cur_te[0] != 'v' or val_te[0] != 'v':
                return ('r', '(%s + %s)' % (self.R(cur_te), self.R(val_te)))
            return ('v', 'v_add(%s, %s)' % (self.V(cur_te), self.V(val_te)))
        if o in '-*':
            return ('r', '(%s %s %s)' % (self.R(cur_te), o, self.R(val_te)))
        if o == '/':
            return ('r', 'gm_div(%s, %s)' % (self.R(cur_te), self.R(val_te)))
        if o == '%':
            return ('r', 'gm_mod(%s, %s)' % (self.R(cur_te), self.R(val_te)))
        if o in '|&^':
            return ('r', '((gmreal)((int32_t)(%s) %s (int32_t)(%s)))' % (self.R(cur_te), o, self.R(val_te)))
        raise CodegenError(op)

    def combine(self, cur_te, val_te, op, ctx):
        return self.V(self.combine_te(cur_te, val_te, op, ctx))

    # ------------------------------------------------------------------
    def incdec(self, e, ctx, as_expr=False):
        op, lv, prefix = e[1], e[2], e[3]
        delta = ('r', '1.0f')
        aop = '+=' if op == '++' else '-='
        if not as_expr:
            self.store(lv, delta, ctx, aop)
            return None
        # expression form: evaluate via statement-expression
        old = self.expr(lv, ctx)
        t = self.tmp(ctx, 'x')
        saved = ctx['out']; ctx['out'] = []
        ind = ctx['indent']; ctx['indent'] = 0
        self.store(lv, delta, ctx, aop)
        body = ' '.join(ctx['out'])
        ctx['out'] = saved; ctx['indent'] = ind
        new = self.expr(lv, ctx)
        if prefix:
            return ('r', '({ %s %s; })' % (body, self.R(new)))
        return ('r', '({ gmreal %s = %s; %s %s; })' % (t, self.R(old), body, t))

    # ------------------------------------------------------------------
    # calls
    # ------------------------------------------------------------------
    def call(self, e, ctx):
        name, args = e[1], e[2]
        # v1.5 LOGIC: inline predicates (exactly the REQ chains of scrIsSearching / scrEnemyIsAttacking, see gm.h);
        # only for the call shape the game uses: scrIsSearching(sprite_index) / scrEnemyIsAttacking(sprite_index)
        if name in ('scrIsSearching', 'scrEnemyIsAttacking') and len(args) == 1 and args[0][0] == 'id' and args[0][1] == 'sprite_index':
            te = self.expr(args[0], ctx)
            m = re.fullmatch(r'\(\(gmreal\)(\w+)->sprite_index\)', te[1]) if te[0] == 'r' else None
            if m and (name == 'scrIsSearching' or m.group(1) == 'self'):
                return ('b', '%s(%s->sprite_index)' % ('gm_is_searching_i' if name == 'scrIsSearching' else 'gm_is_attacking_i', m.group(1)))
        if name in self.scr_index:
            argv = [self.V(self.expr(a, ctx)) for a in args]
            if argv:
                return ('v', 'S_%s(self, other, %d, (Value[]){%s})' % (cname(name), len(argv), ', '.join(argv)))
            return ('v', 'S_%s(self, other, 0, NULL)' % cname(name))
        self.builtins_used[name] += 1
        if name == 'event_inherited':
            return ('r', '(%s, 0.0f)' % self.inherited_call(ctx))
        if name == 'instance_destroy' and not args:
            return ('r', '(gm_instance_destroy(self), 0.0f)')
        if name in TYPED:
            ret, params, needself = TYPED[name]
            cargs = []
            for i, pt in enumerate(params):
                if i < len(args):
                    te = self.expr(args[i], ctx)
                    cargs.append(self.R(te) if pt == 'r' else self.V(te))
                else:
                    cargs.append('0.0f' if pt == 'r' else 'VR(0)')
            if needself:
                cargs = ['self'] + cargs
            code = 'F_%s(%s)' % (name, ', '.join(cargs))
            if ret == '-':
                return ('r', '(%s, 0.0f)' % code)
            return (ret, code)
        # generic builtin
        argv = [self.V(self.expr(a, ctx)) for a in args]
        if argv:
            return ('v', 'B_%s(self, other, %d, (Value[]){%s})' % (cname(name), len(argv), ', '.join(argv)))
        return ('v', 'B_%s(self, other, 0, NULL)' % cname(name))

    def inherited_call(self, ctx):
        if ctx['kind'] != 'event':
            return '(void)0'
        obj, et, en = ctx['event']
        par = self.p.objects[obj]['parent']
        while par:
            fn = self.events_table.get((par, et, en))
            if fn:
                return '%s(self, other)' % fn
            par = self.p.objects[par]['parent']
        return '(void)0'

    # ------------------------------------------------------------------
    # statements
    # ------------------------------------------------------------------
    def stmt(self, s, ctx):
        k = s[0]
        if k == 'block':
            for x in s[1]:
                self.stmt(x, ctx)
            return
        if k == 'var':
            for n, init in s[1]:
                if init is not None:
                    self.emit(ctx, 'L_%s = %s;' % (cname(n), self.V(self.expr(init, ctx))))
            return
        if k == 'globalvar':
            return
        if k == 'expr':
            te = self.expr(s[1], ctx)
            e = s[1]
            if (e[0] == 'call' and isinstance(e[1], str) and e[1].startswith('draw_') and not e[1].startswith('draw_set')
                    and e[1] not in self.scr_index and draw_fn_purity('GM_FN_ENTER;' + te[1] + '__ret: ;')[0]):
                # screen drawing whose arguments have no side effects: skipped entirely (arguments included)
                # while draw events only run for their side effects (GM_DRAWING() is false then)
                self.emit(ctx, 'if (GM_DRAWING()) (void)(%s);' % te[1])
                return
            self.emit(ctx, '(void)(%s);' % te[1])
            return
        if k == 'assign':
            op, lv, rhs = s[1], s[2], s[3]
            self.store(lv, self.expr(rhs, ctx), ctx, op)
            return
        if k == 'incdec':
            self.incdec(s, ctx, as_expr=False)
            return
        if k == 'if':
            self.emit(ctx, 'if (%s) {' % self.B(self.expr(s[1], ctx)))
            ctx['indent'] += 1
            self.stmt(s[2], ctx)
            ctx['indent'] -= 1
            if s[3] is not None:
                self.emit(ctx, '} else {')
                ctx['indent'] += 1
                self.stmt(s[3], ctx)
                ctx['indent'] -= 1
            self.emit(ctx, '}')
            return
        if k == 'while':
            lg = self.tmp(ctx, 'lg')
            self.emit(ctx, '{ int32_t %s = 0;' % lg)
            self.emit(ctx, 'while (%s) { if (++%s > 200000) { gm_loopguard_hit(__func__); break; }' % (self.B(self.expr(s[1], ctx)), lg))
            ctx['indent'] += 1
            ctx['breakstack'].append('loop')
            self.stmt(s[2], ctx)
            ctx['breakstack'].pop()
            ctx['indent'] -= 1
            self.emit(ctx, '} }')
            return
        if k == 'do':
            lg = self.tmp(ctx, 'lg')
            self.emit(ctx, '{ int32_t %s = 0;' % lg)
            self.emit(ctx, 'do { if (++%s > 200000) { gm_loopguard_hit(__func__); break; }' % lg)
            ctx['indent'] += 1
            ctx['breakstack'].append('loop')
            self.stmt(s[1], ctx)
            ctx['breakstack'].pop()
            ctx['indent'] -= 1
            self.emit(ctx, '} while (!%s); }' % self.B(self.expr(s[2], ctx)))
            return
        if k == 'for':
            init, cond, step, body = s[1], s[2], s[3], s[4]
            self.emit(ctx, '{')
            ctx['indent'] += 1
            if init is not None:
                self.stmt(init, ctx)
            # step as statement-expression
            stepc = ''
            if step is not None:
                saved = ctx['out']; ctx['out'] = []; ind = ctx['indent']; ctx['indent'] = 0
                self.stmt(step, ctx)
                stepc = '({ %s })' % ' '.join(ctx['out'])
                ctx['out'] = saved; ctx['indent'] = ind
            condc = self.B(self.expr(cond, ctx)) if cond is not None else '1'
            lg = self.tmp(ctx, 'lg')
            self.emit(ctx, 'int32_t %s = 0;' % lg)
            self.emit(ctx, 'for (; %s; %s) { if (++%s > 200000) { gm_loopguard_hit(__func__); break; }' % (condc, stepc, lg))
            ctx['indent'] += 1
            ctx['breakstack'].append('loop')
            self.stmt(body, ctx)
            ctx['breakstack'].pop()
            ctx['indent'] -= 1
            self.emit(ctx, '}')
            ctx['indent'] -= 1
            self.emit(ctx, '}')
            return
        if k == 'repeat':
            t = self.tmp(ctx, 'r')
            self.emit(ctx, '{ int32_t %s = (int32_t)gm_round(%s); while (%s-- > 0) {' % (t, self.R(self.expr(s[1], ctx)), t))
            ctx['indent'] += 1
            ctx['breakstack'].append('loop')
            self.stmt(s[2], ctx)
            ctx['breakstack'].pop()
            ctx['indent'] -= 1
            self.emit(ctx, '} }')
            return
        if k == 'switch':
            self.switch(s, ctx)
            return
        if k == 'with':
            self.with_stmt(s, ctx)
            return
        if k == 'break':
            top = ctx['breakstack'][-1] if ctx['breakstack'] else None
            if top is None:
                # break outside loop acts like exit in GM
                self.emit(ctx, 'goto __ret;')
            elif top.startswith('sw'):
                self.emit(ctx, 'goto %s_end;' % top)
            else:
                self.emit(ctx, 'break;')
            return
        if k == 'continue':
            # find innermost loop (skip switches)
            loops = [b for b in ctx['breakstack'] if not b.startswith('sw')]
            if loops:
                self.emit(ctx, 'continue;')
            else:
                self.emit(ctx, 'goto __ret;')
            return
        if k == 'exit':
            self.emit(ctx, 'goto __ret;')
            return
        if k == 'return':
            if s[1] is not None:
                self.emit(ctx, '__rv = %s; goto __ret;' % self.V(self.expr(s[1], ctx)))
            else:
                self.emit(ctx, 'goto __ret;')
            return
        raise CodegenError('stmt %r' % (k,))

    def switch(self, s, ctx):
        ctx['sw'] += 1
        lab = 'sw%d' % ctx['sw']
        tv = self.tmp(ctx, 's')
        te = self.expr(s[1], ctx)
        self.emit(ctx, '{ Value %s = %s;' % (tv, self.V(te)))
        ctx['indent'] += 1
        cases = s[2]
        default_i = None
        for i, (ce, body) in enumerate(cases):
            if ce is None:
                default_i = i; continue
            if ce == '__pre__':
                continue
            cte = self.expr(ce, ctx)
            self.emit(ctx, 'if (v_eq(%s, %s)) goto %s_c%d;' % (tv, self.V(cte), lab, i))
        if default_i is not None:
            self.emit(ctx, 'goto %s_c%d;' % (lab, default_i))
        else:
            self.emit(ctx, 'goto %s_end;' % lab)
        ctx['breakstack'].append(lab)
        for i, (ce, body) in enumerate(cases):
            self.emit(ctx, '%s_c%d: ;' % (lab, i))
            for st in body:
                self.stmt(st, ctx)
        ctx['breakstack'].pop()
        self.emit(ctx, '%s_end: ;' % lab)
        ctx['indent'] -= 1
        self.emit(ctx, '}')

    def with_stmt(self, s, ctx):
        te = self.expr(s[1], ctx)
        it = self.tmp(ctx, 'w')
        so = self.tmp(ctx, 'so')
        self.emit(ctx, '{ WithIt %s; with_begin(&%s, %s, self, other); Inst* %s = self;' % (it, it, self.R(te), so))
        ctx['indent'] += 1
        self.emit(ctx, 'for (;;) { Inst* self = with_next(&%s); if (!self) break; Inst* other = %s; (void)other;' % (it, so))
        ctx['indent'] += 1
        ctx['breakstack'].append('with')
        self.stmt(s[2], ctx)
        ctx['breakstack'].pop()
        ctx['indent'] -= 1
        self.emit(ctx, '}')
        self.emit(ctx, 'with_end(&%s);' % it)
        ctx['indent'] -= 1
        self.emit(ctx, '}')

    # ------------------------------------------------------------------
    # function generation
    # ------------------------------------------------------------------
    def gen_function(self, cfunc, kind, name, src_or_ast, event=None, is_script=False):
        if is_script and name in NATIVE_SCRIPTS:
            # hand-written runtime implementation (same semantics, faster)
            sig = 'Value %s(Inst* self, Inst* other, int argc, Value* argv)' % cfunc
            nat = 'Value %s(Inst* self, Inst* other, int argc, Value* argv)' % NATIVE_SCRIPTS[name]
            self.protos.append(sig + ';')
            self.protos.append(nat + ';')
            self.funcs.append((cfunc, '/* %s (native) */\n%s {\n    return %s(self, other, argc, argv);\n}' % (name, sig, NATIVE_SCRIPTS[name])))
            return cfunc
        ctx = self.new_ctx(kind, name)
        ctx['event'] = event
        if isinstance(src_or_ast, str):
            try:
                ast = parse(src_or_ast, name)
            except ParseError as ex:
                self.warnings.append('parse error %s: %s' % (name, ex))
                ast = ('block', [])
        else:
            ast = src_or_ast
        self.collect_locals(ast, ctx)
        try:
            self.stmt(ast, ctx)
        except CodegenError as ex:
            self.warnings.append('codegen error %s: %s' % (name, ex))
            ctx['out'] = ['    /* codegen error */']
        body = ctx['out']
        lines = []
        # v1.5 LOGIC: an event whose first statement is `exit` (or that is empty) does nothing: trivial function
        # (no with-stack mark / function-enter bookkeeping); the table entry is kept.
        _first = next((l.strip() for l in body if l.strip() and not l.strip().startswith('/*')), None)
        if not is_script and (_first is None or _first == 'goto __ret;'):
            sig = 'void %s(Inst* self, Inst* other)' % cfunc
            self.protos.append(sig + ';')
            self.funcs.append((cfunc, '/* %s (no-op) */\n%s {\n    (void)self; (void)other;\n}' % (name, sig)))
            return cfunc
        if is_script:
            sig = 'Value %s(Inst* self, Inst* other, int argc, Value* argv)' % cfunc
        else:
            sig = 'void %s(Inst* self, Inst* other)' % cfunc
        self.protos.append(sig + ';')
        lines.append('/* %s */' % name)
        lines.append(sig + ' {')
        if not is_script:
            lines.append('    int argc = 0; Value* argv = NULL; (void)argc; (void)argv;')
        lines.append('    Value __rv = VR(0); (void)__rv; int __wm = with_mark(); GM_FN_ENTER;')
        for n in sorted(ctx['locals']):
            lines.append('    Value L_%s = VR(0);' % cname(n))
        lines.extend(body)
        lines.append('__ret: ;')
        lines.append('    with_reset(__wm); GM_FN_LEAVE;')
        if is_script:
            lines.append('    return __rv;')
        lines.append('}')
        self.funcs.append((cfunc, '\n'.join(lines)))
        return cfunc

    def event_code_ast(self, o, e):
        """Combine an event's action list into one AST (handles D&D question actions)."""
        stmts = []
        pending_q = None
        for a in e['actions']:
            if a['id'] == '603':
                st = self.parse_safe(a['args'][0][1], '%s_ev%d_%s' % (o['name'], e['type'], e['num']))
            elif a['id'] == '601':
                scr = (a.get('script') or [None])[0]
                if scr and scr in self.scr_index:
                    st = ('expr', ('call', scr, []))
                else:
                    st = ('block', [])
            elif a['id'] == '612':
                var, val, op = a['args'][0][1], a['args'][1][1], a['args'][2][1]
                lv = self.parse_safe(var + '=0', 'dnd')['block'] if False else None
                ve = parse('__q=(' + var + ')', 'dnd')[1][0][3]
                vv = parse('__q=(' + val + ')', 'dnd')[1][0][3]
                ops = {'0': '==', '1': '<', '2': '>', '3': '<=', '4': '>=', '5': '!='}
                cond = ('bin', ops.get(op, '=='), ve, vv)
                if a['isnot'] == '-1':
                    cond = ('un', '!', cond)
                pending_q = cond
                continue
            else:
                self.warnings.append('unsupported D&D action %s in %s' % (a['id'], o['name']))
                continue
            if pending_q is not None:
                st = ('if', pending_q, st, None)
                pending_q = None
            stmts.append(st)
        return ('block', stmts)

    def parse_safe(self, src, name):
        try:
            return parse(src, name)
        except ParseError as ex:
            self.warnings.append('parse error %s: %s' % (name, ex))
            return ('block', [])

    def compile_all(self):
        p = self.p
        apply_ds_patches(p)
        # pass 1: register event function names (needed by event_inherited)
        evlist = []
        for o in p.objects.values():
            for e in o['events']:
                if e['type'] == 4:
                    key = (o['name'], 4, e['ename'])
                    fn = 'E_%s_col_%s' % (cname(o['name']), cname(e['ename'] or 'x'))
                else:
                    key = (o['name'], e['type'], e['num'])
                    fn = 'E_%s_%d_%d' % (cname(o['name']), e['type'], e['num'])
                if key in self.events_table:
                    fn += '_b'
                self.events_table[key] = fn
                evlist.append((o, e, key, fn))
        # pre-scan globalvar declarations everywhere
        for s in p.scripts.values():
            for m in re.finditer(r'\bglobalvar\s+([A-Za-z_][A-Za-z0-9_\s,]*)', s):
                for n in m.group(1).split(','):
                    self.globalvars.add(n.strip())
        # scripts
        for n in p.script_names:
            self.gen_function('S_%s' % cname(n), 'script', n, p.scripts[n], is_script=True)
        # events
        for o, e, key, fn in evlist:
            ast = self.event_code_ast(o, e)
            self.gen_function(fn, 'event', '%s ev %s' % (o['name'], key[1:]), ast, event=key)
        # room creation code + instance creation code
        self.room_code = {}
        self.inst_code = {}
        for r in p.room_order:
            rm = p.rooms[r]
            if rm['code'].strip():
                fn = 'R_%s' % cname(r)
                self.gen_function(fn, 'room', 'room code ' + r, rm['code'])
                self.room_code[r] = fn
            for i, inst in enumerate(rm['instances']):
                if inst.get('code', '').strip():
                    fn = 'I_%s_%d' % (cname(r), i)
                    self.gen_function(fn, 'inst', 'inst code %s %s' % (r, inst.get('name')), inst['code'])
                    self.inst_code[(r, i)] = fn

    # ------------------------------------------------------------------
    # output
    # ------------------------------------------------------------------
    def resolve_events(self):
        """per object: dict of event key -> function (with inheritance)."""
        res = {}
        def get(oname):
            if oname in res: return res[oname]
            o = self.p.objects[oname]
            d = {}
            if o['parent'] and o['parent'] in self.p.objects:
                d.update(get(o['parent']))
            for (on, t, n), fn in self.events_table.items():
                if on == oname:
                    d[(t, n)] = fn
            res[oname] = d
            return d
        for n in self.p.object_order:
            get(n)
        return res

    def write(self, outdir, nfiles=24):
        os.makedirs(outdir, exist_ok=True)
        p = self.p
        # ---- ids header
        h = ['/* generated by gmlc.py -- do not edit */', '#ifndef GM_IDS_H', '#define GM_IDS_H']
        h.append('#define GM_NUM_OBJECTS %d' % len(p.object_order))
        h.append('#define GM_NUM_SPRITES %d' % len(p.sprite_order))
        h.append('#define GM_NUM_SOUNDS %d' % len(p.sound_order))
        h.append('#define GM_NUM_ROOMS %d' % len(p.room_order))
        h.append('#define GM_NUM_BACKGROUNDS %d' % len(p.bg_order))
        h.append('#define GM_NUM_FONTS %d' % len(p.font_order))
        h.append('#define GM_NUM_SCRIPTS %d' % len(p.script_names))
        h.append('#define GM_NUM_VARS %d' % len(self.vars))
        h.append('#define GM_NUM_GVARS %d' % len(self.gvars))
        h.append('#define GM_NUM_STRINGS %d' % len(self.strings))
        for n, i in self.obj_index.items(): h.append('#define OBJ_%s %d' % (cname(n), i))
        for n, i in self.spr_index.items(): h.append('#define SPR_%s %d' % (cname(n), i))
        for n, i in self.snd_index.items(): h.append('#define SND_%s %d' % (cname(n), i))
        for n, i in self.room_index.items(): h.append('#define RM_%s %d' % (cname(n), i))
        for n, i in self.font_index.items(): h.append('#define FNT_%s %d' % (cname(n), i))
        for n, i in self.vars.items(): h.append('#define VAR_%s %d' % (cname(n), i))
        for n, i in self.gvars.items(): h.append('#define GVAR_%s %d' % (cname(n), i))
        for n, i in BV_ID.items(): h.append('#define BV_%s %d' % (n, i))
        for n, i in BG_ID.items(): h.append('#define BG_%s %d' % (n, i))
        h.append('#endif')
        open(os.path.join(outdir, 'gm_ids.h'), 'w').write('\n'.join(h) + '\n')

        # ---- prototypes header
        bnames = sorted(n for n in self.builtins_used if n not in TYPED and n not in ('event_inherited',))
        ph = ['/* generated */', '#ifndef GM_GEN_H', '#define GM_GEN_H', '#include "gm.h"', '#include "gm_ids.h"']
        ph.extend(self.protos)
        for b in bnames:
            ph.append('Value B_%s(Inst* self, Inst* other, int argc, Value* argv);' % cname(b))
        ph.append('#endif')
        open(os.path.join(outdir, 'gm_gen.h'), 'w').write('\n'.join(ph) + '\n')
        open(os.path.join(outdir, 'builtins_used.txt'), 'w').write('\n'.join(
            '%s %d %s' % (b, self.builtins_used[b], 'typed' if b in TYPED else 'generic') for b in sorted(self.builtins_used)) + '\n')

        # ---- code files
        chunks = [[] for _ in range(nfiles)]
        sizes = [0] * nfiles
        for fn, text in self.funcs:
            j = sizes.index(min(sizes))
            chunks[j].append(text); sizes[j] += len(text)
        for j in range(nfiles):
            with open(os.path.join(outdir, 'gm_code%02d.c' % j), 'w') as f:
                f.write('/* generated by gmlc.py */\n#include "gm_gen.h"\n#pragma GCC diagnostic ignored "-Wunused-label"\n#pragma GCC diagnostic ignored "-Wunused-variable"\n#pragma GCC diagnostic ignored "-Wunused-but-set-variable"\n\n')
                f.write('\n\n'.join(chunks[j]))
                f.write('\n')

        # ---- tables: objects, events, strings, script table, room code
        t = ['/* generated tables */', '#include "gm_gen.h"', '']
        # strings
        t.append('const GMStrLit gm_strlits[%d] = {' % max(1, len(self.strings)))
        for s, i in sorted(self.strings.items(), key=lambda x: x[1]):
            b = s.encode('cp1252', errors='replace')
            t.append('  { %d, %s },' % (len(b), cstr(s)))
        if not self.strings: t.append('  {0, ""},')
        t.append('};')
        # var names (debug + save)
        t.append('const char* const gm_var_names[%d] = {' % max(1, len(self.vars)))
        for n, i in sorted(self.vars.items(), key=lambda x: x[1]):
            t.append('  "%s",' % n)
        t.append('};')
        t.append('const char* const gm_gvar_names[%d] = {' % max(1, len(self.gvars)))
        for n, i in sorted(self.gvars.items(), key=lambda x: x[1]):
            t.append('  "%s",' % n)
        t.append('};')
        # events resolution
        res = self.resolve_events()
        # collect all event keys used, indexed per object as sorted list
        t.append('')
        for oname in p.object_order:
            evs = res[oname]
            items = sorted((k, v) for k, v in evs.items() if k[0] != 4)
            t.append('static const GMEvEntry ev_%s[] = {' % cname(oname))
            for (et, en), fn in items:
                t.append('  { %d, %d, %s },' % (et, en, fn))
            t.append('  { -1, -1, 0 } };')
            cols = sorted((k, v) for k, v in evs.items() if k[0] == 4)
            t.append('static const GMColEntry col_%s[] = {' % cname(oname))
            for (et, en), fn in cols:
                if en in self.obj_index:
                    t.append('  { %d, %s },' % (self.obj_index[en], fn))
            t.append('  { -1, 0 } };')
        t.append('')
        t.append('const GMObject gm_objects[GM_NUM_OBJECTS] = {')
        for oname in p.object_order:
            o = p.objects[oname]
            par = self.obj_index.get(o['parent'], -1) if o['parent'] else -1
            spr = self.spr_index.get(o['sprite'], -1) if o['sprite'] else -1
            msk = self.spr_index.get(o['mask'], -1) if o['mask'] else -1
            t.append('  { "%s", %d, %d, %d, %d, %d, %d, %d, ev_%s, col_%s },' % (
                oname, par, spr, msk, o['depth'], int(o['visible']), int(o['solid']), int(o['persistent']),
                cname(oname), cname(oname)))
        t.append('};')
        # draw-type event purity lists (see draw_fn_purity)
        texts = dict(self.funcs)
        drawfns = sorted(set(fn for (on, et, en), fn in self.events_table.items() if et == 8))
        pureset = set()
        while True:   # fixed point (draw events calling inherited pure draw events)
            nset = set(fn for fn in drawfns if draw_fn_purity(texts.get(fn, ''), pureset)[0])
            if nset == pureset: break
            pureset = nset
        pure, impure = [], []
        reasons = collections.Counter()
        for fn in drawfns:
            ok, why = draw_fn_purity(texts.get(fn, ''), pureset)
            (pure if ok else impure).append(fn)
            if not ok: reasons[why] += 1
        self.purity_stats = (len(pure), len(impure), reasons.most_common(12))
        t.append('const GMEventFn gm_draw_fns_pure[] = {')
        for fn in pure: t.append('  %s,' % fn)
        t.append('  0 };')
        t.append('const GMEventFn gm_draw_fns_impure[] = {')
        for fn in impure: t.append('  %s,' % fn)
        t.append('  0 };')
        # scripts table
        t.append('const GMScriptFn gm_scripts[GM_NUM_SCRIPTS] = {')
        for n in p.script_names:
            t.append('  S_%s,' % cname(n))
        t.append('};')
        t.append('const char* const gm_script_names[GM_NUM_SCRIPTS] = {')
        for n in p.script_names:
            t.append('  "%s",' % n)
        t.append('};')
        # room code
        t.append('const GMEventFn gm_room_code[GM_NUM_ROOMS] = {')
        for r in p.room_order:
            t.append('  %s,' % self.room_code.get(r, '0'))
        t.append('};')
        # instance creation code table (by room, list)
        for r in p.room_order:
            rm = p.rooms[r]
            t.append('static const GMEventFn icode_%s[] = {' % cname(r))
            for i in range(len(rm['instances'])):
                t.append('  %s,' % self.inst_code.get((r, i), '0'))
            t.append('  0 };')
        t.append('const GMEventFn* const gm_inst_code[GM_NUM_ROOMS] = {')
        for r in p.room_order:
            t.append('  icode_%s,' % cname(r))
        t.append('};')
        # names for debug
        for kind, lst in (('sprite', p.sprite_order), ('room', p.room_order), ('sound', p.sound_order),
                          ('font', p.font_order), ('background', p.bg_order)):
            t.append('const char* const gm_%s_names[%d] = {' % (kind, max(1, len(lst))))
            for n in lst:
                t.append('  "%s",' % n)
            t.append('};')
        open(os.path.join(outdir, 'gm_tables.c'), 'w').write('\n'.join(t) + '\n')


if __name__ == '__main__':
    proj = pickle.load(open(sys.argv[1], 'rb'))
    c = Compiler(proj)
    c.compile_all()
    c.write(sys.argv[2])
    print('functions', len(c.funcs), 'vars', len(c.vars), 'gvars', len(c.gvars), 'strings', len(c.strings))
    print('draw purity: pure %d impure %d reasons %s' % c.purity_stats)
    print('warnings', len(c.warnings))
    for w in c.warnings[:30]:
        print('  ', w)
    pickle.dump(dict(vars=c.vars, gvars=c.gvars, obj_index=c.obj_index, spr_index=c.spr_index,
                     snd_index=c.snd_index, room_index=c.room_index, font_index=c.font_index,
                     bg_index=c.bg_index), open(os.path.join(sys.argv[2], 'symbols.pkl'), 'wb'))
