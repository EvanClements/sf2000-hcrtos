#include <getopt.h>
#include <signal.h>
#include <errno.h>
#include <pthread.h>
#include <dirent.h>

#include <hcuapi/audsink.h>
#include <time.h>
#include "com_api.h"
#include "lvgl/lvgl.h"
#include "../lvgl/src/misc/lv_types.h"
#include "key.h"
#include "hcuapi/gpio.h"
#include "hcuapi/pinpad.h"
#include <ffplayer.h>
#include "vidsink_test.h"
#include "fb0_test.h"
#include "avinput_test.h"
#include "retro_main.h"

/* Test selector -- at most one should be 1; all 0 restores normal
 * boot-video behavior. See the respective test sources /
 * docs/PLATFORM_NOTES.md for what these diagnostics are and how to read
 * their output (no UART on this unit -- LED blink codes + SD card log).
 * Current focus: RUN_FB0_TEST, reused this round to verify the 9 MHz
 * panel-retiming DTS change (fb0_test's vsync-locked FPS loop should now
 * read ~66.7 fps, was ~49). The sf2000_input module still awaits its own
 * on-hardware round -- flip back to RUN_AVINPUT_TEST for that.
 * RUN_RETRO_TEST exercises the libretro shim + test core; RUN_RETRO_FCEUMM
 * runs a .nes ROM through the statically linked FCEUmm core. */
#define RUN_VIDSINK_TEST 0
#define RUN_FB0_TEST 0
#define RUN_AVINPUT_TEST 0
#define RUN_RETRO_TEST 0
#define RUN_RETRO_FCEUMM 0
#define RUN_RETRO_GAMBATTE 0
#define RUN_RETRO_MODULE 1
#define FCEUMM_ROM_PATH "/mnt/sda1/ROMs/nes/game.nes"
#define GAMBATTE_ROM_PATH "/mnt/sda1/ROMs/gb/game.gb"
#define MODULE_CORE_ID "fceumm"
#define MODULE_ROM_PATH "/mnt/sda1/ROMs/nes/game.nes"


static void exit_console(int signo)
{
    printf("%s(), signo: %d, error: %s\n", __FUNCTION__, signo, strerror(errno));

    api_watchdog_stop();

    exit(0);
}

static void event_handler(lv_event_t * e)
{
    lv_event_code_t code = lv_event_get_code(e);
//    lv_obj_t * obj = lv_event_get_target(e);
    uint32_t vkey = VKEY_NULL;
    lv_group_t *group = lv_group_get_default();

    if (code == LV_EVENT_KEY)
    {
        uint32_t value = lv_indev_get_key(lv_indev_get_act());
        vkey = key_convert_vkey(value);

        if (V_KEY_UP == vkey)
        {
            lv_group_focus_prev(group);
        }
        else if (V_KEY_DOWN == vkey)
        {
            lv_group_focus_next(group);
        }
        else
        {
            api_control_send_key(vkey);
        }
    }
}

static void *watchdog_task(void *arg)
{
    while (1)
    {
        usleep(3 * 1000 * 1000);
        api_watchdog_feed();
    }
}

static void start_watchdog_task()
{
    pthread_t pid;

#ifdef WATCHDOG_KERNEL_FEED
    return ;
#endif

    pthread_create(&pid, NULL, watchdog_task, NULL);
}

void list_dir(char* dir_name)
{
    DIR *dirp = NULL;
    struct dirent *entry = NULL;
    int check_count = 10;
    char sub_path[1024];
    while(check_count --) {
        if ((dirp = opendir(dir_name)) == NULL) {
            api_sleep_ms(100);
            continue;
        }

        while (1) {
            entry = readdir(dirp);
            if (!entry)
                break;

            if(!strcmp(entry->d_name, ".") ||
               !strcmp(entry->d_name, "..")){
                //skip the upper dir
                continue;
            }

            if (strlen(entry->d_name)){
                printf("(%d) %s / %s", entry->d_type, dir_name, entry->d_name);
                printf("\n");
                memset(&sub_path[0], 0, sizeof(sub_path));
                if (entry->d_type == 4) { //dir
                    if (!strcmp(dir_name, "/"))
                        sprintf(sub_path, "/%s", entry->d_name);
                    else
                        sprintf(sub_path, "%s/%s", dir_name, entry->d_name);
                    list_dir(sub_path);
                }
            }

        }
        break;
    }
}

void setUpPins()
{
    gpio_configure(PINPAD_R07, GPIO_DIR_OUTPUT); //Speaker Disable
    gpio_set_output(PINPAD_R07, false); // high = disable, low = enable;

    gpio_configure(PINPAD_R05, GPIO_DIR_OUTPUT); //LCD backlight gate (historic "AV/LCD switch" label was wrong)
    gpio_set_output(PINPAD_R05, false); // low = backlight on, high = off; PWM_2 mux on this pad is the dimming path (PLATFORM_NOTES)

    gpio_configure(PINPAD_L00, GPIO_DIR_OUTPUT); //Charging LED
    gpio_set_output(PINPAD_L00, false); // high = off, low = on;

    gpio_configure(PINPAD_T07, GPIO_DIR_OUTPUT); //Speaker fix?
    gpio_set_output(PINPAD_T07, true); // high = off, low = on;
}

static void *m_video_player = NULL;

void playVideo()
{
    char *file_path = "media/mmcblk0p2/video_test.mp4";

    HCPlayerInitArgs player_args;
    memset(&player_args, 0, sizeof(player_args));
    player_args.uri = file_path;
    player_args.msg_id = 0;
    player_args.sync_type = HCPLAYER_VIDEO_MASTER;

    m_video_player = hcplayer_create(&player_args);
    if (!m_video_player)
    {
        printf("hcplayer_create() fail!\n");
        return;
    }

    hcplayer_play(m_video_player);
}

void * main_sf2000(void *arg)
{
    printf("%s %d\n", __FUNCTION__,__LINE__);
    api_sleep_ms(2000); //Wait 2 seconds for mmc to init
    printf("%s %d\n", __FUNCTION__,__LINE__);
    setUpPins();
    printf("%s %d\n", __FUNCTION__,__LINE__);
    printf("Welcom to SF2000!\n");
    //list_dir("/");
    printf("%s %d\n", __FUNCTION__,__LINE__);
    app_ffplay_init();

    start_watchdog_task();

    api_system_init();
    api_video_init();
    api_audio_init();
    printf("%s %d\n", __FUNCTION__,__LINE__);
#if RUN_AVINPUT_TEST
    avinput_test_run(); /* does not return */
#elif RUN_FB0_TEST
    fb0_test_run(); /* does not return */
#elif RUN_VIDSINK_TEST
    vidsink_test_run(); /* does not return */
#elif RUN_RETRO_TEST
    retro_main_run(NULL); /* does not return (test core pattern) */
#elif RUN_RETRO_FCEUMM
    retro_main_run(FCEUMM_ROM_PATH); /* does not return (FCEUmm) */
#elif RUN_RETRO_GAMBATTE
    retro_main_run(GAMBATTE_ROM_PATH); /* does not return (Gambatte) */
#elif RUN_RETRO_MODULE
    retro_main_run_module(MODULE_CORE_ID, MODULE_ROM_PATH); /* does not return */
#else
    playVideo();
#endif
    printf("After Logo!\n");

    //api_lvgl_init(OSD_MAX_WIDTH, OSD_MAX_HEIGHT);

    /*Handle LitlevGL tasks (tickless mode)*/
    while (1)
    {
        //lv_task_handler();
        usleep(1000);//frank, the sleep time will result in the OSD UI flush
    }

    printf("sf2000_demo exit!\n");

    return 0;
}

