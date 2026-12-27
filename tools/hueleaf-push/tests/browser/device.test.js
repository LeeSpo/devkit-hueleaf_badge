const assert = require('node:assert/strict');
const test = require('node:test');
const { createApp, tick } = require('./harness');

test('switching tabs preserves previews and drafts', async (t) => {
    const { node, image, draft } = await createApp(t, { connected: false });
    image.frameId = 'prepared-image';
    draft.orderDirty = true;
    draft.settingsDirty = true;
    draft.selectionDirty = true;
    node('tab-library').onclick();
    assert.equal(node('view-upload').hidden, true);
    assert.equal(node('view-library').hidden, false);
    assert.equal(node('tab-library')['aria-selected'], 'true');
    assert.equal(image.frameId, 'prepared-image', 'switching tasks preserves the prepared image');
    assert.equal(
        draft.orderDirty && draft.settingsDirty && draft.selectionDirty,
        true,
        'switching tasks preserves drafts'
    );
    node('tab-library').onkeydown({ key: 'ArrowRight', preventDefault() {} });
    assert.equal(node('view-display').hidden, false);
    assert.equal(node('tab-display').tabIndex, 0);
    assert.equal(node('tab-display').focused, true);
    node('returnupload').onclick();
    assert.equal(node('view-upload').hidden, false);
    assert.equal(node('view-display').hidden, true);
});

test('settings follow the latest complete refresh and block writes during list reads', async (t) => {
    const { node, mock, refresh, stripRequests, infoReplies } = await createApp(t, { connected: false });
    assert.equal(node('fullimage').disabled, true);
    assert.equal(node('fullimage').indeterminate, true);
    node('port').value = 'FAKE';
    await refresh();
    assert.equal(node('fullimage').disabled, false);
    assert.equal(node('fullimage').checked, false);
    mock.info = { ...mock.info, strip: false };
    await refresh();
    assert.equal(node('fullimage').checked, true, 'connecting reads the saved setting');
    assert.equal(stripRequests.length, 0, 'connecting never changes the device setting');

    // A delayed list is part of the refresh. Writes must not strand it midway.
    mock.holdList = true;
    const inventory = refresh();
    await tick();
    assert.equal(node('fullimage').disabled, true);
    assert.equal(node('save-remote-pin').disabled, true);
    await node('fullimage').onchange();
    assert.equal(stripRequests.length, 0);
    mock.holdList = false;
    mock.replyList(mock.selectionListing);
    await inventory;
    assert.equal(node('fullimage').disabled, false);
    assert.equal(node('save-remote-pin').disabled, false);
    // A response from an older refresh cannot overwrite a newer device state.
    mock.holdInfo = true;
    const staleRefresh = refresh();
    await tick();
    mock.holdInfo = false;
    await refresh();
    infoReplies.shift()({ ...mock.info, strip: true });
    await staleRefresh;
    assert.equal(node('fullimage').checked, true);
});

test('PIN changes require confirmation', async (t) => {
    const { node, mock, httpRequests } = await createApp(t);

    node('remote-pin').value = '12a4';
    await node('save-remote-pin').onclick();
    assert.equal(httpRequests.filter((r) => r.path === '/api/remote-pin').length, 0);
    node('remote-pin').value = '0123';
    await node('save-remote-pin').onclick();
    assert.equal(
        httpRequests.filter((r) => r.path === '/api/remote-pin').length,
        0,
        'confirmation is required'
    );
    mock.confirmed = true;
    await node('save-remote-pin').onclick();
    assert.deepEqual(httpRequests.filter((r) => r.path === '/api/remote-pin').at(-1).body, {
        port: 'FAKE',
        pin: '0123'
    });
    assert.equal(node('remote-pin').value, '', 'PIN is cleared after saving');
    assert.match(node('remote-pin-status').textContent, /重启/);
    mock.confirmed = false;
});

test('display changes preserve edits and recover after rejection or disconnect', async (t) => {
    const { node, mock, image, draft, syncControls, refresh, stripRequests, uploads, requests } =
        await createApp(t);
    image.frameId = 'existing-preview';
    draft.orderDirty = true;
    syncControls();
    node('fullimage').checked = true;
    const hideStrip = node('fullimage').onchange();
    await tick();
    assert.deepEqual(stripRequests[0].body, { port: 'FAKE', on: false });
    for (const id of ['fullimage', 'send', 'finish', 'port', 'rescan', 'refresh', 'saveplan']) {
        assert.equal(node(id).disabled, true, `${id} is disabled while changing display mode`);
    }
    await node('fullimage').onchange();
    await node('send').onclick();
    await node('finish').onclick();
    assert.equal(stripRequests.length, 1);
    assert.equal(uploads.length, 0);
    stripRequests[0].resolve({ ok: true });
    await hideStrip;
    assert.equal(node('fullimage').checked, true);
    assert.equal(node('fullimage').disabled, false);
    assert.equal(image.frameId, 'existing-preview', 'changing display mode preserves the prepared image');
    assert.equal(draft.orderDirty, true, 'changing display mode preserves unsaved ordering');
    assert.equal(requests.length, 0, 'changing display mode does not reconvert the image');

    node('fullimage').checked = false;
    const showStrip = node('fullimage').onchange();
    await tick();
    assert.deepEqual(stripRequests[1].body, { port: 'FAKE', on: true });
    stripRequests[1].resolve({ ok: true });
    await showStrip;
    assert.equal(node('fullimage').checked, false);

    node('fullimage').checked = true;
    const failedStrip = node('fullimage').onchange();
    await tick();
    stripRequests[2].resolve({ ok: false, error: '设置失败' });
    await failedStrip;
    assert.equal(node('fullimage').checked, false, 'failed setting is restored from INFO');
    assert.equal(node('fullimage').disabled, false);
    assert.equal(node('msg').textContent, '设置失败');

    // A lost reply may follow a successful device change: INFO is authoritative.
    node('fullimage').checked = true;
    const lostStripAck = node('fullimage').onchange();
    await tick();
    mock.info = { ...mock.info, strip: false };
    stripRequests[3].resolve({ ok: false, error: '未收到回复' });
    await lostStripAck;
    assert.equal(node('fullimage').checked, true);

    node('fullimage').checked = false;
    const unpluggedStrip = node('fullimage').onchange();
    await tick();
    mock.infoError = new Error('USB gone');
    stripRequests[4].resolve({ ok: false, error: '设备已断开' });
    await unpluggedStrip;
    assert.equal(node('fullimage').disabled, true);
    assert.equal(node('fullimage').indeterminate, true);
    mock.infoError = null;
    await refresh();
    assert.equal(node('fullimage').checked, true);
    assert.equal(node('fullimage').disabled, false);

    mock.info = { ...mock.info, ready: false };
    await refresh();
    assert.equal(node('fullimage').disabled, true);
    mock.info = { ...mock.info, ready: true, strip: undefined };
    await refresh();
    assert.equal(node('fullimage').disabled, true);
    assert.equal(node('fullimage').indeterminate, true);
    await node('fullimage').onchange();
    assert.equal(stripRequests.length, 5, 'unknown device state must not be changed');
});
