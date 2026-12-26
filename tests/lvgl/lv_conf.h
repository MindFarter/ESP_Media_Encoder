/* Only what a small design would switch on. The image widget is off on purpose: the player must not need it. */
#ifndef LV_CONF_H
#define LV_CONF_H
#define LV_COLOR_DEPTH 16
#ifndef LV_MEM_SIZE
#define LV_MEM_SIZE (256 * 1024U)
#endif
#define LV_USE_LOG 1
#define LV_LOG_PRINTF 1
#define LV_USE_ASSERT_STYLE 1
#define LV_USE_ASSERT_OBJ 1
#define LV_USE_IMAGE 0
#define LV_USE_ANIMIMG 0
#define LV_USE_IMAGEBUTTON 0
#define LV_USE_CANVAS 0
#define LV_USE_CALENDAR 0
#define LV_USE_CHART 0
#define LV_USE_KEYBOARD 0
#define LV_USE_LIST 0
#define LV_USE_MENU 0
#define LV_USE_MSGBOX 0
#define LV_USE_SPINBOX 0
#define LV_USE_TABVIEW 0
#define LV_USE_WIN 0
#define LV_USE_FILE_EXPLORER 0
#define LV_USE_LOTTIE 0
#define LV_USE_SCALE 0
#endif
