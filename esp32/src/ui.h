// The SW Pad screen on the 7" display (LVGL): same behaviour as the phone pad.
#pragma once

void ui_create();
void ui_loop(); // call often from loop(): applies PC state, results, new icons
