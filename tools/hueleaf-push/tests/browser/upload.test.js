const assert = require('node:assert/strict');
const test = require('node:test');
const { createApp, tick, result } = require('./harness');

test('batch uploads keep the latest preview and retry session finish safely', async (t) => {
    const {
        node,
        mock,
        device,
        image,
        transfers,
        syncControls,
        convert,
        uploads,
        stripRequests,
        requests,
        httpRequests,
        intervals
    } = await createApp(t);
    Object.assign(image, { frameId: 'new-file', src: 'data:new', filename: 'new.png' });
    syncControls();
    const upload = node('send').onclick();
    await tick();
    assert.equal(uploads[0].id, 'new-file');
    assert.equal(uploads[0].show, false);
    assert.equal(node('finish').disabled, true);
    assert.equal(node('fullimage').disabled, true);
    await node('fullimage').onchange();
    assert.equal(stripRequests.length, 0, 'uploading cannot change display mode');
    await node('finish').onclick();
    assert.equal(httpRequests.filter((x) => x.path === '/api/reboot').length, 0);
    const duringUpload = convert();
    await tick();
    requests[0].resolve(result('new-preview-during-upload'));
    await duringUpload;
    assert.equal(node('send').disabled, true, 'converting cannot enable a second concurrent upload');
    mock.finishUpload({ state: 'ok', done: 1, total: 1 });
    await upload;
    assert.equal(image.frameId, 'new-preview-during-upload');
    assert.equal(node('send').disabled, false, 'latest valid preview remains sendable after upload');
    assert.equal(node('pct').textContent, '✓ 已保存，可继续发送下一张');

    // Three independent images can be sent without displaying or rebooting.
    for (let n = 2; n <= 3; ++n) {
        image.frameId = `image-${n}`;
        syncControls();
        const next = node('send').onclick();
        await tick();
        mock.finishUpload({ state: 'ok', done: 1, total: 1 });
        await next;
        assert.equal(node('send').disabled, false);
    }
    assert.equal(uploads.length, 3);
    assert(uploads.every((x) => x.show === false));
    assert.equal(httpRequests.filter((x) => x.path === '/api/reboot').length, 0);

    // Finishing only releases the session. A lost reply is safe to retry.
    assert.equal(node('finish').disabled, false);
    assert.equal(node('fullimage').disabled, true);
    assert.equal(node('port').disabled, true);
    assert(intervals.some((x) => x.delay === 10000));
    await transfers.keepalive();
    assert(httpRequests.some((x) => x.path === '/api/session' && x.body.action === 2));
    mock.sessionFailure = '未收到回复';
    await node('finish').onclick();
    assert.equal(device.batchActive, true);
    assert.equal(node('finish').disabled, false);
    assert(node('msg').textContent.includes('结束传图未确认'));
    mock.sessionFailure = null;
    await node('finish').onclick();
    assert.equal(device.batchActive, false);
    assert.equal(node('finish').disabled, true);
    assert.equal(node('fullimage').disabled, false);
    assert.equal(node('port').disabled, false);
    assert.equal(node('pct').textContent, '✓ 传图已结束，画面保持原样');
    assert.equal(httpRequests.filter((x) => x.path === '/api/reboot' || x.path === '/api/show').length, 0);
    assert.equal(uploads.length, 3, 'finishing does not upload the prepared preview again');
});

test('heartbeat accepts a session expired by firmware', async (t) => {
    const { node, device, syncControls, transfers } = await createApp(t);
    // Firmware expiry stops heartbeats without starting another session.
    device.batchActive = true;
    syncControls();
    await transfers.keepalive();
    assert.equal(device.batchActive, false);
    assert(node('msg').textContent.includes('会话已结束'));
});

test('busy devices are retried and unsupported uploads stay disabled', async (t) => {
    const { node, mock, image, refresh, runTimer, device, uploads } = await createApp(t);
    image.frameId = 'ready';
    mock.info = { ...mock.info, state: 'refreshing' };
    await refresh();
    assert.equal(node('send').disabled, true);
    mock.info = { ...mock.info, state: 'idle', upload_session_supported: false };
    await runTimer(1000);
    assert(node('uploadhint').textContent.includes('整批按键保护'));
    assert.equal(node('send').disabled, false, 'old firmware retains quiet upload support');

    mock.info = { ...mock.info, upload_session_supported: true };
    mock.listBusy = true;
    await refresh();
    assert.equal(device.connected, true, 'a busy list reply is not a disconnection');
    assert.equal(node('send').disabled, true);
    assert(node('dev').textContent.includes('维护中'));
    mock.listBusy = false;
    await runTimer(1000);
    assert.equal(node('send').disabled, false);

    mock.info = { ...mock.info, upload_no_refresh: false };
    await refresh();
    assert.equal(node('send').disabled, true, 'old firmware cannot silently refresh during an upload');
    assert(node('msg').textContent.includes('升级'));
    await node('send').onclick();
    assert.equal(uploads.length, 0);
});

test('cardless preview never queries the library or begins a session', async (t) => {
    const { node, mock, image, refresh, device, uploads, httpRequests } = await createApp(t, {
        connected: false
    });
    node('port').value = 'FAKE';
    // The cardless send action refreshes the screen without querying the library or starting a session.
    mock.info = {
        ...mock.info,
        ready: false,
        tf: false,
        state: 'idle',
        usb_preview_ready: true,
        upload_session_active: false
    };
    image.frameId = 'cardless';
    device.batchActive = false;
    const listsBefore = httpRequests.filter((x) => x.path.startsWith('/api/list')).length;
    await refresh();
    assert.equal(node('send').textContent, '发送并显示');
    assert.equal(node('send').disabled, false);
    assert.equal(node('finish').hidden, true);
    const cardless = node('send').onclick();
    await tick();
    assert.equal(uploads.at(-1).preview, true);
    mock.finishUpload({ state: 'ok', done: 1, total: 1 });
    await cardless;
    assert.equal(node('pct').textContent, '✓ 已显示，可继续发送下一张');
    assert.equal(device.batchActive, false);
    assert.equal(httpRequests.filter((x) => x.path.startsWith('/api/list')).length, listsBefore);
    assert(!httpRequests.some((r) => r.path === '/api/session'));
});
