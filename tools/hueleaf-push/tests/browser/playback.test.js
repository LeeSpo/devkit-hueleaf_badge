const assert = require('node:assert/strict');
const test = require('node:test');
const { createApp, tick } = require('./harness');

async function library(t) {
    const app = await createApp(t, { connected: false });
    const { node, mock, refresh } = app;
    node('port').value = 'FAKE';
    mock.info = {
        ...mock.info,
        slideshow_supported: true,
        slideshow_enabled: true,
        slideshow_interval_min: 20,
        slideshow_state: 'usb_paused',
        slideshow_behavior_version: 2,
        tap_wake_supported: true,
        tap_wake: false,
        remote_sleep_managed: false,
        slideshow_selection_supported: true,
        name: 'a.bin',
        n: 4
    };
    const items = ['a.bin', 'b.bin', 'c.bin', 'd.bin'].map((id) => ({ id, label: id, selected: true }));
    mock.selectionListing = {
        connected: true,
        items,
        selection: { token: '0000000000000001', custom: false, fault: false, items }
    };
    await refresh();
    return app;
}

test('partial saves preserve drafts and retry only unconfirmed changes', async (t) => {
    const { node, mock, draft, planDirty, windowHandlers, httpRequests, planRequests, pollPlayback } =
        await library(t);
    assert(node('playback-status').textContent.includes('暂停'));
    assert(node('playback-next').textContent.includes('b.bin'));
    assert(node('playback-note').textContent.includes('新图自动加入'));
    const checks = () => node('cards').querySelectorAll('input');
    checks()[1].checked = false;
    checks()[1].onchange();
    node('slideinterval').value = '30';
    node('slideinterval').oninput();
    node('cards').children[3].querySelectorAll('button')[0].onclick();
    assert.equal(planDirty(), true);
    assert(node('playback-plan').textContent.includes('20 分钟'), 'confirmed interval survives draft');
    assert(
        node('playback-next').textContent.includes('b.bin'),
        'draft selection/order do not alter planned next'
    );
    let prevented = false;
    windowHandlers.beforeunload({
        preventDefault() {
            prevented = true;
        }
    });
    assert(prevented, 'all draft types protect navigation');
    mock.confirmed = false;
    await node('refresh').onclick();
    assert.equal(planDirty(), true, 'cancelled reload preserves drafts');
    node('port').value = 'SECOND';
    await node('port').onchange();
    assert.equal(node('port').value, 'FAKE', 'cancelled device switch restores port');
    const combined = node('saveplan').onclick();
    await tick();
    assert.deepEqual(planRequests[0].body, {
        port: 'FAKE',
        token: '0000000000000001',
        order: ['a.bin', 'b.bin', 'd.bin', 'c.bin'],
        names: ['a.bin', 'd.bin', 'c.bin'],
        settings: { enabled: true, interval_min: 30, tap_wake: false }
    });
    assert.equal(node('saveplan').disabled, true);
    assert.equal(node('fullimage').disabled, true);
    const beforeSavePoll = httpRequests.length;
    await pollPlayback();
    await node('cards').children[0].querySelectorAll('button')[2].onclick();
    assert.equal(httpRequests.length, beforeSavePoll, 'saving blocks reads and other device writes');
    planRequests[0].resolve({
        ok: false,
        confirmed: ['order', 'selection'],
        failed: 'settings',
        error: '写卡失败',
        info: { ...mock.info },
        selection: {
            token: '0000000000000002',
            custom: true,
            fault: false,
            items: ['a.bin', 'b.bin', 'd.bin', 'c.bin'].map((id) => ({ id, selected: id !== 'b.bin' }))
        }
    });
    await combined;
    assert.equal(draft.orderDirty || draft.selectionDirty, false);
    assert.equal(draft.settingsDirty, true);
    assert(node('msg').textContent.includes('已保存：图库顺序、轮播名单'));
    assert(node('playback-next').textContent.includes('d.bin'));
    assert(node('playback-plan').textContent.includes('20 分钟'));
    const retry = node('saveplan').onclick();
    await tick();
    assert.equal('names' in planRequests[1].body, false, 'retry only submits unconfirmed changes');
    planRequests[1].resolve({
        ok: true,
        confirmed: ['settings'],
        info: { ...mock.info, slideshow_interval_min: 30 },
        selection: mock.selectionListing.selection
    });
    await retry;
    assert.equal(planDirty(), false);
    assert.equal(node('msg').dataset.kind, 'success');
    assert(node('playback-plan').textContent.includes('30 分钟'));
    assert(node('playback-note').textContent.includes('新图需手动勾选'));
});

test('timer changes keep dynamic selection and empty lists show the correct state', async (t) => {
    const { node, mock, refresh, planRequests } = await library(t);
    // Timer-only saves never turn the default dynamic list into a static list.
    mock.selectionListing.selection.custom = false;
    await refresh();
    node('slideinterval').value = '31';
    node('slideinterval').oninput();
    const timerOnly = node('saveplan').onclick();
    await tick();
    assert.equal('names' in planRequests[0].body, false);
    planRequests[0].resolve({
        ok: true,
        confirmed: ['settings'],
        info: { ...mock.info, slideshow_interval_min: 31 },
        selection: mock.selectionListing.selection
    });
    await timerOnly;
    // Summary handles explicit empty and sole-current lists without a misleading "running" state.
    mock.selectionListing.items = mock.selectionListing.items.map((it) => ({ ...it, selected: false }));
    mock.selectionListing.selection = {
        ...mock.selectionListing.selection,
        token: '0000000000000003',
        custom: true
    };
    await refresh();
    assert(node('playback-status').textContent.includes('没有参与图片'));
    mock.selectionListing.items[0].selected = true;
    await refresh();
    assert(node('playback-status').textContent.includes('保持当前图片'));
    mock.info = { ...mock.info, remote_sleep_managed: true };
    await refresh();
    assert.equal(node('tapwake').disabled, true);
    assert(node('tapwakestatus').textContent.includes('自动管理'));
    mock.info = { ...mock.info, slideshow_behavior_version: undefined };
    await refresh();
    assert(node('playback-note').textContent.includes('旧固件'));
});

test('lost saves and external changes require readback before retry', async (t) => {
    const { node, mock, refresh, planRequests, draft, planDirty } = await library(t);
    // A lost save response keeps the draft and requires readback before retry.
    node('selectnone').onclick();
    const uncertain = node('saveplan').onclick();
    await tick();
    planRequests
        .at(-1)
        .resolve({ ok: false, confirmed: [], failed: 'selection', error: '无应答', state_unknown: true });
    await uncertain;
    assert.equal(draft.selectionDirty, true);
    assert.equal(node('saveplan').disabled, true);
    await refresh();
    assert.equal(draft.unknown, false);
    // Incoming gallery changes protect all drafts until explicitly reloaded.
    mock.selectionListing.selection.token = '0000000000000004';
    await refresh();
    assert.equal(draft.conflict, true);
    assert.equal(node('saveplan').disabled, true);
    mock.confirmed = true;
    await node('refresh').onclick();
    mock.confirmed = false;
    assert.equal(planDirty() || draft.conflict, false);
});

test('legacy lists select all and disconnect preserves the last state', async (t) => {
    const { node, mock, refresh, gallery, device, syncControls } = await library(t);
    // Older slideshow firmware has no selection protocol: its implicit list is all images.
    mock.info = { ...mock.info, slideshow_selection_supported: false, slideshow_behavior_version: undefined };
    mock.selectionListing = {
        connected: true,
        items: mock.selectionListing.items.map(({ id, label }) => ({ id, label: label || id }))
    };
    await refresh();
    assert(!node('playback-status').textContent.includes('没有参与图片'));
    assert.equal(gallery.savedItems.filter((it) => it.selected).length, 4);
    device.connected = false;
    syncControls();
    assert(node('playback-status').textContent.includes('最后确认'));
});

test('stale polling cannot overwrite a newer SHOW', async (t) => {
    const { node, mock, device, pollPlayback, infoReplies } = await library(t);
    // A pending read must not overwrite a newer SHOW, even if it resolves last.
    const firstRow = node('cards').children[0];
    await pollPlayback();
    assert.equal(node('cards').children[0], firstRow, 'unchanged status does not replace gallery rows');
    mock.holdInfo = true;
    const stalePoll = pollPlayback();
    await tick();
    mock.holdInfo = false;
    const show = node('cards').children[1].querySelectorAll('button')[2].onclick();
    assert.equal(node('fullimage').disabled, true);
    assert.equal(node('port').disabled, true);
    await show;
    const shown = mock.info.name;
    assert.equal(shown, mock.selectionListing.items[1].id);
    infoReplies.shift()({ ...mock.info, name: 'old.bin' });
    await stalePoll;
    assert.equal(device.info.name, shown);
    assert(node('playback-next').textContent.includes(shown));
    assert.equal(node('port').disabled, false);
});
