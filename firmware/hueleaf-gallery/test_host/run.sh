#!/bin/sh
# Compile and run as separate commands so set -e propagates both failures.
set -eu
case "$#:${1-}" in
    0:) sanitize=1 ;;
    1:--quick) sanitize=0 ;;
    *) echo "Usage: $0 [--quick]" >&2; exit 2 ;;
esac

cd "$(dirname "$0")"
out=$(mktemp -d "${TMPDIR:-/tmp}/hueleaf-host.XXXXXX")
# Clang may emit a .dSYM directory alongside a test binary.
trap 'rm -rf "$out"' EXIT
trap 'exit 1' HUP INT TERM

run_test() {
    name=$1
    shift
    # Instrument selected tests in place, so each configuration runs once.
    if [ "$1" = --sanitize ]; then
        shift
        if [ "$sanitize" = 1 ]; then
            set -- -g -fsanitize=address,undefined -fno-omit-frame-pointer "$@"
        fi
    fi
    "${CC:-cc}" -O1 -Wall "$@" -o "$out/$name"
    UBSAN_OPTIONS=halt_on_error=1 "$out/$name"
}

M=../main/screen_driver
run_test mono_fast_test --sanitize -Wextra -Istub -I$M mono_fast_test.c $M/mono_fast.c
run_test hl_cfg_test -I../main hl_cfg_test.c ../main/hl_cfg.c
run_test slideshow_policy_test -I../main slideshow_policy_test.c ../main/slideshow_policy.c
run_test slideshow_test -Islideshow_stubs -Iproto_stubs -I../main \
    slideshow_test.c ../main/slideshow_policy.c ../main/hl_cfg.c ../main/runtime_state.c
run_test tap_wake_test -Itap_wake_stubs -Islideshow_stubs -Iproto_stubs -Irtc_stubs -I../main \
    tap_wake_test.c ../main/imu/tap_guard.c ../main/runtime_state.c
run_test fw_retire_test -I../main fw_retire_test.c ../main/fw_retire.c
run_test tap_guard_test -I../main/imu tap_guard_test.c ../main/imu/tap_guard.c
run_test runtime_state_test -std=gnu11 -Wextra -Igallery_stubs -I../main runtime_state_test.c ../main/runtime_state.c
run_test status_cache_test -std=gnu11 -Wextra -Iproto_stubs -I../main -DSTATUS_CACHE_SOURCE='"../main/status_cache.c"' \
    status_cache_test.c ../main/runtime_state.c
run_test proto_test --sanitize -std=gnu11 -Wextra -Iproto_stubs -I../main -DPROTO_SOURCE='"../main/proto.c"' \
    proto_test.c ../main/proto_device.c ../main/proto_preview.c \
    ../main/runtime_state.c ../main/slideshow_policy.c

run_gallery() {
    test_name=$1
    shift
    run_test "$test_name" "$@" -std=gnu11 -Wextra -Igallery_stubs -I../main -I../main/pmic -I../main/rtc \
        -I../main/imu -I../main/screen_driver "$test_name.c" ../main/runtime_state.c
}

run_gallery gallery_test --sanitize -DGALLERY_SOURCE='"../main/gallery.c"'
run_gallery gallery_link_test -include gallery_stubs/host_string.h \
    ../main/gallery.c ../main/gallery_catalog.c ../main/gallery_selection.c \
    ../main/gallery_persistence.c ../main/gallery_render.c ../main/gallery_picker.c \
    ../main/file_store.c ../main/frame.c
run_gallery gallery_catalog_test --sanitize
run_gallery gallery_refresh_test
run_gallery gallery_startup_test --sanitize
run_gallery gallery_mono_image_test ../main/frame.c
run_gallery gallery_selection_test --sanitize
run_gallery gallery_labels_test
echo "OK runtime/cache/protocol/gallery session checks"
run_test tf_card_test -std=c11 -Wextra -Werror -Itf_stubs tf_card_test.c

run_test remote_policy_test -Wextra -I../main remote_policy_test.c ../main/remote_policy.c
run_test remote_lifecycle_test -Wextra -Iremote_stubs -I../main \
    remote_lifecycle_test.c ../main/remote_policy.c ../main/runtime_state.c
run_test buttons_test -Wextra -Iremote_stubs -I../main -I../main/pmic buttons_test.c
run_test logbuf_retention_test -Wextra -Iremote_stubs -I../main logbuf_retention_test.c

run_test remote_frame_test -Istub -I../main -I../main/screen_driver remote_frame_test.c ../main/frame.c

run_test mono_bitmap_test --sanitize -Wextra -Istub -I$M mono_bitmap_test.c $M/mono_fast.c

run_test screen_mono_test --sanitize -Wextra -DCONFIG_HL_MONO_FAST=1 -Iscreen_stubs -Istub -I$M \
    screen_mono_test.c $M/screen_driver.c $M/mono_fast.c

run_test screen_mono_disabled_test --sanitize -Wextra -DCONFIG_HL_MONO_FAST=0 -Iscreen_stubs -Istub -I$M \
    screen_mono_test.c $M/screen_driver.c $M/mono_fast.c

run_test usb_watch_test -Wextra -Iusb_wake_stubs -Iremote_stubs -I../main usb_watch_test.c
run_test usb_wake_test -Wextra -Iusb_wake_stubs -Iremote_stubs -I../main \
    usb_wake_test.c ../main/runtime_state.c
