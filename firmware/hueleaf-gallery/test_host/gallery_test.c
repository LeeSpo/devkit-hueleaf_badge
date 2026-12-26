#include "gallery_fixture.h"

static void test_button_navigation(void)
{
    /* Left/BOOT goes back; right/PEK goes forward, wrapping at both ends. */
    assert(gallery.count==3 && gallery.current==0);
    int before=shows;
    assert(gallery_btn_boot_short()); run_gallery_once(); assert(gallery.current==2);
    assert(gallery_btn_pek_short()); run_gallery_once(); assert(gallery.current==0);
    assert(gallery_btn_pek_short()); run_gallery_once(); assert(gallery.current==1);
    assert(gallery_btn_boot_short()); run_gallery_once(); assert(gallery.current==0);
    assert(shows==before+4);
    assert(gallery_tap_next()); run_gallery_once(); assert(gallery.current==1);

    /* Refreshing and queued input must not accumulate extra navigation. */
    gallery.rendering=true;
    int old=notifications;
    before=shows;
    assert(!gallery_btn_boot_short() && !gallery_btn_pek_short() && !gallery_tap_next());
    assert(gallery.pending==0 && notifications==old && shows==before);
    gallery.rendering=false;
    assert(gallery_btn_boot_short());
    old=notifications;
    assert(!gallery_btn_boot_short() && !gallery_btn_pek_short() && !gallery_tap_next());
    assert(notifications==old && shows==before);
    run_gallery_once(); assert(gallery.current==0 && shows==before+1);
}

static void test_picker_controls(void)
{
    /* Exercise both picker modes across a page boundary without drawing it. */
    int count=gallery.count, before=shows;
    gallery.count=PK_ROWS+2;
    assert(gallery_btn_boot_long() && pk_on && pk_cur==gallery.current);
    assert(gallery_btn_boot_short() && pk_cur==1);
    assert(gallery_btn_pek_short() && pk_cur==PK_ROWS);
    assert(gallery_btn_pek_short() && pk_cur==0);
    tap_on=true;
    assert(gallery_btn_pek_short() && pk_cur==gallery.count-1);
    assert(gallery_btn_boot_short() && pk_cur==0);
    assert(gallery_tap_next() && pk_cur==PK_ROWS);
    tap_on=false;
    gallery.count=count; pk_cur=gallery.current;
    assert(gallery_btn_boot_long() && pk_confirm);
    assert(gallery_picker_step()==portMAX_DELAY && !pk_on && !gallery.force && shows==before);

    /* Long-press selection still displays the highlighted image. */
    assert(gallery_btn_boot_long() && pk_on);
    assert(gallery_btn_boot_short() && pk_cur==1);
    assert(gallery_btn_boot_long() && pk_confirm);
    assert(gallery_picker_step()==portMAX_DELAY && !pk_on);
    run_gallery_once(); assert(gallery.current==1 && shows==before+1);
}

int main(void) {
    fail_alloc=1; assert(gallery_prepare()==ESP_ERR_NO_MEM); assert(!s_sd && !s_state);
    fail_alloc=alloc_calls+2; int old_deletes=deletes;
    assert(gallery_prepare()==ESP_ERR_NO_MEM); assert(deletes==old_deletes+1); assert(!s_sd && !s_state);
    fail_alloc=0; assert(gallery_prepare()==ESP_OK); void *sd=s_sd, *state=s_state; int calls=alloc_calls;
    assert(gallery_prepare()==ESP_OK && s_sd==sd && s_state==state && alloc_calls==calls);
    assert(!gallery_is_ready()); gallery_set_ready(true); assert(gallery_is_ready()); gallery_set_ready(false); assert(!gallery_is_ready());
    gallery.count=0; gallery.current=-1; assert(gallery_render_initial()==ESP_OK && shows==1);
    display_result=ESP_FAIL; assert(gallery_render_initial()==ESP_FAIL && shows==2); display_result=ESP_OK;
    gallery.count=1; gallery.current=0; strcpy(gallery.names[0],"one.bin"); gallery.strip=false;
    assert(gallery_render_initial()==ESP_OK && shows==3); assert(shown_byte()==0x55);
    task_result=0; assert(gallery_start_task()==ESP_ERR_NO_MEM); task_result=pdPASS; assert(gallery_start_task()==ESP_OK);
    gallery.count=0; gallery.current=-1; int before=shows; if (!setjmp(escape)) gallery_task(NULL); assert(waits==1 && shows==before);
    int old=notifications;
    gallery.force=false; gallery_rescan(false);
    assert(notifications==old && !gallery.force && shows==before);
    gallery_rescan(true); assert(notifications==old+1 && gallery.force);
    /* Quiet scanning preserves the current file even when new names sort
     * before it, without drawing or changing the persisted selection. */
    card_names[0]="one.bin"; card_names[1]="z-last.bin"; card_count=2;
    gallery.count=1; gallery.current=0; strcpy(gallery.names[0],"one.bin"); strcpy(saved_name,"one.bin");
    gallery.force=false; old=notifications; before=shows;
    assert(gallery_rescan(false)==2);
    card_names[2]="a-first.bin"; card_count=3;
    assert(gallery_rescan(false)==3 && gallery.current==1 && !strcmp(gallery.names[gallery.current],"one.bin"));
    assert(notifications==old && shows==before && !gallery.force && !strcmp(saved_name,"one.bin"));
    assert(gallery_init()==ESP_OK && gallery.current==1 && !strcmp(gallery.names[gallery.current],"one.bin"));
    assert(gallery_render_initial()==ESP_OK);
    assert(shown_byte()==0x55);
    /* An overwrite stays invisible until explicitly drawn/restarted. */
    frame_byte=0x66; old=notifications; before=shows;
    gallery_rescan(false); assert(notifications==old && shows==before);
    assert(gallery_init()==ESP_OK && gallery.current==1);
    assert(gallery_render_initial()==ESP_OK);
    assert(shown_byte()==0x66);
    /* Starting with an empty card: uploads leave the empty message intact,
     * and startup later selects the first image. */
    card_count=0; saved_name[0]=0; assert(gallery_init()==ESP_OK && gallery.count==0);
    assert(gallery_render_initial()==ESP_OK); old=notifications; before=shows;
    card_count=3; gallery_rescan(false);
    assert(notifications==old && shows==before && !gallery.force);
    assert(gallery_init()==ESP_OK && gallery.current==0 && !strcmp(gallery.names[0],"a-first.bin"));
    assert(gallery_render_initial()==ESP_OK);
    gallery_set_ready(true);
    test_button_navigation();
    test_picker_controls();
    /* Session admission and physical input share the same state lock. */
    old=notifications; before=shows;
    assert(gallery_upload_session_begin());
    assert(!gallery_btn_boot_short() && !gallery_btn_pek_short());
    assert(!gallery_btn_boot_long() && !gallery_tap_next());
    gallery_nav(1); gallery_set_strip(true);
    assert(gallery_show_name("one.bin")==ESP_ERR_INVALID_STATE);
    assert(gallery.pending==0 && !gallery.request[0] && !gallery.force && !pk_on);
    assert(notifications==old && shows==before);
    assert(runtime_session_end());
    assert(notifications==old && shows==before);
    assert(gallery_btn_boot_short() && gallery.pending==-1);
    assert(!gallery_upload_session_begin());
    gallery.pending=0;
    assert(gallery_upload_file_begin());
    old=notifications;
    assert(!gallery_btn_boot_long() && !gallery_btn_boot_short() && !gallery_btn_pek_short() && !gallery_tap_next());
    assert(gallery.pending==0 && notifications==old);
    runtime_file_end();
    assert(gallery_btn_boot_long() && pk_on);
    assert(!gallery_upload_session_begin());
    pk_on=false; pk_drawn=false; pk_dirty=false; gallery.force=false;
    gallery.current=-1; before=shows;
    assert(gallery_btn_pek_short()); run_gallery_once();
    assert(gallery.current==0 && shows==before+1);  /* First next after a formerly empty album. */
    before=shows;
    assert(gallery_render_scheduled(gallery.names[0]) == ESP_OK && gallery.current == 1 && shows == before + 1);
    assert(gallery_render_scheduled(gallery.names[2]) == ESP_OK && gallery.current == 0 && shows == before + 2);
    before=shows;
    int ok_before=frame_ok;
    char persisted_before[64]; strcpy(persisted_before, saved_name);
    uint64_t retained_content;
    assert(file_fingerprint(gallery.names[2], &retained_content));
    gallery_view_saved(2, gallery.count, gallery.names[2], retained_content);
    gallery_boot_init(true);
    assert(gallery_restore_retained(gallery.names[2]) == ESP_OK && gallery.current == 2 && shows == before);
    assert(frame_ok == ok_before + 1 && !gallery.force && !strcmp(saved_name, persisted_before));
    assert(gallery_restore_retained("missing.bin") == ESP_OK && gallery.current == 2 && shows == before + 1);
    int old_cur = gallery.current;
    display_result=ESP_FAIL;
    assert(gallery_render_scheduled(gallery.names[0]) == ESP_FAIL && gallery.current == old_cur);
    display_result=ESP_OK;
    gallery.current=0;
    int activity_before=activity_count;
    slide_due=false; assert(!gallery_auto_next()); slide_due=true;
    assert(gallery_auto_next() && !gallery_sleep_begin() && activity_count == activity_before);
    run_gallery_once(); assert(gallery.current == 1);
    assert(gallery_sleep_begin());
    assert(!gallery_auto_next() && !gallery_btn_pek_short() && !gallery_upload_session_begin());
    runtime_sleep_end();
    gallery.count=1; gallery.current=0; before=shows;
    assert(file_fingerprint(gallery.names[0], &retained_content));
    gallery_view_saved(0, gallery.count, gallery.names[0], retained_content);
    gallery_boot_init(true);
    assert(gallery_render_scheduled(gallery.names[0]) == ESP_OK && shows == before);
    assert(gallery_restore_retained(gallery.names[0]) == ESP_OK && shows == before);
    assert(!gallery_auto_next());
    gallery.count=0; gallery.current=-1;
    assert(gallery_sleep_begin()); runtime_sleep_end();
    assert(frame_ok > 0 && frame_failed > 0);
    /* BLE admission reserves queued navigation before render task starts. */
    gallery.count=3; gallery.current=0; gallery.force=false; gallery.pending=0; gallery.request[0]=0; s_view.magic=0;
    before=shows;
    assert(gallery_remote_request(+1, NULL) == ESP_OK);
    assert(runtime_remote_operation_pending());
    assert(gallery_remote_request(+1, NULL) == ESP_ERR_INVALID_STATE);
    assert(!gallery_btn_pek_short() && !gallery_sleep_begin() && !gallery_upload_session_begin());
    run_gallery_once();
    assert(gallery.current == 1 && shows == before+1 && !runtime_remote_operation_pending());
    before=shows;
    assert(gallery_restore_remote("removed.bin") == ESP_OK);
    assert(gallery.current == 0 && !gallery.force && shows == before+1);
    assert(gallery_remote_request(0, "removed.bin") == ESP_ERR_NOT_FOUND);
    assert(!runtime_remote_operation_pending());
    assert(gallery_remote_request(0, gallery.names[0]) == ESP_OK);
    display_result=ESP_FAIL;
    run_gallery_once();
    assert(!runtime_remote_operation_pending() && gallery.current == 0);
    display_result=ESP_OK;


    /* Timed navigation and timer boot use the same name-based filter.
     * Manual navigation still uses the complete gallery. */
    card_names[0]="a.bin"; card_names[1]="b.bin"; card_names[2]="c.bin"; card_names[3]="d.bin";
    card_count=4; selection_text="HLSEL1\na.bin\nc.bin\n";
    gallery_rescan(false); gallery.current=0; gallery.force=false; before=shows;
    assert(gallery_auto_next()); run_gallery_once(); assert(gallery.current==2 && shows==before+1);
    assert(gallery_auto_next()); run_gallery_once(); assert(gallery.current==0);
    assert(gallery_btn_pek_short()); run_gallery_once(); assert(gallery.current==1); /* B remains manual */
    assert(gallery_auto_next()); run_gallery_once(); assert(gallery.current==2);
    before=shows;
    assert(gallery_render_scheduled("b.bin")==ESP_OK && gallery.current==2 && shows==before+1);
    assert(gallery_render_scheduled("c.bin")==ESP_OK && gallery.current==0 && shows==before+2);
    assert(gallery_render_scheduled("missing.bin")==ESP_OK && gallery.current==0);
    selection_text="HLSEL1\nc.bin\n"; gallery_rescan(false);
    assert(gallery_auto_next()); run_gallery_once(); assert(gallery.current==2);
    before=shows;
    assert(!gallery_auto_next());
    assert(gallery_render_scheduled("c.bin")==ESP_OK && shows==before);
    assert(file_fingerprint("b.bin", &retained_content));
    gallery_view_saved(1, gallery.count, "b.bin", retained_content);
    gallery_boot_init(true);
    assert(gallery_restore_retained("b.bin")==ESP_OK && gallery.current==1 && shows==before);
    assert(gallery_auto_next()); run_gallery_once(); assert(gallery.current==2);
    selection_text="HLSEL1\n"; gallery_rescan(false); before=shows;
    assert(!gallery_auto_next());
    assert(file_fingerprint("b.bin", &retained_content));
    gallery_view_saved(1, gallery.count, "b.bin", retained_content);
    gallery_boot_init(true);
    assert(gallery_render_scheduled("b.bin")==ESP_OK && gallery.current==1 && shows==before);
    assert(gallery_sleep_begin()); runtime_sleep_end();
    assert(gallery_btn_pek_short()); run_gallery_once(); assert(gallery.current==2);
    selection_text="broken\n"; gallery_rescan(false); before=shows;
    runtime_snapshot_t snapshot; runtime_snapshot(&snapshot);
    assert(snapshot.slideshow_fault && !gallery_auto_next());
    assert(file_fingerprint("b.bin", &retained_content));
    gallery_view_saved(1, gallery.count, "b.bin", retained_content);
    gallery_boot_init(true);
    assert(gallery_render_scheduled("b.bin")==ESP_OK && shows==before);
    selection_text=NULL; gallery_rescan(false); gallery.current=0;
    assert(gallery_auto_next()); run_gallery_once(); assert(gallery.current==1); /* missing file = legacy all */
    /* All compact UI entrances must use MonoFast, including external frames. */
    static uint8_t external[FRAME_UI_BYTES];
    int mono_before=mono_calls;
    assert(gallery_show_ui_frame(external)==ESP_OK && last_mono_bitmap==external);
    assert(runtime_display_begin());
    render_picker(0,1,gallery.names);
    assert(last_mono_bitmap==gallery_frame && mono_calls==mono_before+2);
    display_result=ESP_FAIL;
    assert(gallery_show_ui_frame(external)==ESP_FAIL);
    runtime_snapshot(&snapshot); assert(!snapshot.display);
    display_result=ESP_OK;
    return 0;
}
