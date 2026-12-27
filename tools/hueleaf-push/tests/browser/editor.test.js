const assert = require('node:assert/strict');
const test = require('node:test');
const { createApp, tick, result } = require('./harness');

test('conversion coalesces edits and ignores stale or failed results', async (t) => {
    const { node, image, editor, convert, requests, runTimer } = await createApp(t);
    node('mode').value = 'photo';
    image.src = 'data:first';
    image.filename = 'first.png';
    const first = convert();
    await tick();
    node('mode').value = 'fine';
    convert();
    node('mode').value = 'illustration';
    convert();
    assert.equal(requests.length, 1, 'coalesce changes while an expensive conversion runs');
    assert.equal(requests[0].body.include_fitted, false);
    assert.equal(node('send').disabled, true);
    requests[0].resolve(result('stale-photo'));
    await first;
    await tick();
    assert.equal(requests.length, 2);
    assert.equal(requests[1].body.mode, 'illustration', 'next request uses latest mode');
    assert.equal(image.frameId, null, 'stale result cannot become sendable');
    requests[1].resolve(result('latest-flat'));
    await tick();
    await tick();
    assert.equal(image.frameId, 'latest-flat');
    assert.equal(node('prev').src, 'latest-flat');
    assert.equal(node('send').disabled, false);

    node('mode').value = 'fine';
    const failed = convert();
    await tick();
    requests[2].reject(new Error('conversion failed'));
    await failed;
    assert.equal(image.frameId, null);
    assert.equal(node('send').disabled, true, 'failed conversion cannot send an older frame');

    // Editing invalidates an in-flight result immediately, before debounce.
    const editing = convert();
    await tick();
    editor.changed();
    requests[3].resolve(result('old-placement'));
    await editing;

    assert.equal(image.frameId, null);
    assert.equal(node('send').disabled, true);

    runTimer(350);
    await tick();
    assert.equal(requests.length, 5, 'the debounced edit submits a fresh conversion');
    requests.at(-1).resolve(result('after-edit'));
    await tick();
    assert.equal(image.frameId, 'after-edit');
});

test('latest file wins when reads finish out of order', async (t) => {
    const { node, readers, images, requests, image } = await createApp(t);
    // An earlier asynchronous file load must not replace a newly selected file.
    for (const name of ['old.png', 'new.png'])
        node('file').onchange({ target: { files: [{ name, type: 'image/png' }] } });
    readers[0].result = 'data:old';
    await readers[0].onload();
    assert.equal(images.length, 0);
    readers[1].result = 'data:new';
    await readers[1].onload();
    images[0].onload();
    await tick();
    assert.equal(requests[0].body.image, 'data:new');
    requests[0].resolve(result('new-file'));
    await tick();
    await tick();
    assert.equal(image.frameId, 'new-file');
    assert.equal(node('send').disabled, false);
});

test('decimal zoom preserves the centre and persists placement', async (t) => {
    const { node, image, editor, convert, requests, httpRequests, loadImage } = await createApp(t);
    await loadImage();
    // Decimal percentages use the fill-relative scale and preserve the centre.
    image.width = 960;
    image.height = 1440;
    image.scale = 0.5;
    image.ox = 0;
    image.oy = 0;
    editor.layout();
    assert.equal(node('zpct').disabled, false);
    node('zpct').value = '100.5';
    node('zpct').onchange();

    assert(Math.abs(image.scale - 0.5025) < 1e-12);
    assert(Math.abs((480 / 2 - image.ox) / image.scale - 480) < 1e-10);
    assert(Math.abs((720 / 2 - image.oy) / image.scale - 720) < 1e-10);
    assert.equal(Number(node('zpct').value), 100.5);
    assert.equal(image.frameId, null, 'manual scaling invalidates the old preview');
    editor.savePlace();
    const placement = httpRequests.filter((x) => x.path === '/api/settings' && x.body).at(-1);
    assert(Math.abs(Object.values(placement.body.placements)[0].scale - 0.5025) < 1e-12);
    const decimalConversion = convert();
    await tick();
    assert(Math.abs(requests.at(-1).body.place.scale - 0.5025) < 1e-12);
    requests.at(-1).resolve(result('decimal-scale'));
    await decimalConversion;

    for (const value of ['', 'invalid', '0', '-5']) {
        node('zpct').value = value;
        node('zpct').onchange();
        assert.equal(Number(node('zpct').value), 100.5, 'invalid input restores the current percentage');
        assert.equal(image.frameId, 'decimal-scale');
    }
    for (const [value, expected] of [
        ['1', 10],
        ['2500', 2000]
    ]) {
        node('zpct').value = value;
        node('zpct').onchange();

        assert.equal(Number(node('zpct').value), expected, 'manual input respects zoom limits');
    }
    node('zs').value = '25';
    node('zs').oninput();
    assert.equal(Number(node('zpct').value), 128.4, 'slider updates the decimal percentage');
    editor.zoomAt(1.01, 240, 360);
    assert.equal(Number(node('zpct').value), 129.69, 'wheel zoom updates the decimal percentage');
    node('bfill').onclick();
    assert.equal(Number(node('zpct').value), 100, 'presets update the percentage');
});

test('snap guides follow pointer capture, zoom, modifiers and rotation', async (t) => {
    const { node, image, editor, convert, requests, httpRequests, documentHandlers, loadImage } =
        await createApp(t);
    await loadImage();
    // Smart guides use CSS-pixel thresholds and preserve snapped placement.
    const event = (type, x = 0, y = 0, extra = {}) => {
        const ev = {
            type,
            clientX: x,
            clientY: y,
            pointerId: 1,
            button: 0,
            isPrimary: true,
            altKey: false,
            ...extra
        };
        for (const fn of node('edit').handlers[type] || []) fn(ev);
    };
    const key = (type) => {
        for (const fn of documentHandlers[type] || []) fn({ key: 'Alt' });
    };
    const begin = (width = 300, height = 500) => {
        Object.assign(image, {
            src: null,
            rawImg: { naturalWidth: width, naturalHeight: height },
            width,
            height,
            rot: 0,
            scale: 1,
            ox: -100,
            oy: -100,
            frameId: 'before-drag'
        });
        node('frame').clientWidth = 240;
        node('snap').checked = true;
        event('pointerdown');
        assert.equal(image.frameId, null, 'dragging invalidates the previously prepared frame');
    };
    for (const [x, y, gx, gy] of [
        [0, 0, 'left', 'top'],
        [90, 110, 'center-x', 'center-y'],
        [180, 220, 'right', 'bottom']
    ]) {
        begin();
        const mx = (x + 100 + 8) / 2,
            my = (y + 100 - 8) / 2;
        event('pointermove', mx, my);
        assert.equal(image.ox, x);
        assert.equal(image.oy, y);
        assert.equal(node('snap-' + gx).hidden, false);
        assert.equal(node('snap-' + gy).hidden, false);
        event('pointerup', mx, my);
        assert.equal(image.ox, x);
        assert.equal(image.oy, y, 'release retains the snapped coordinates');
        assert.equal(node('snap-' + gx).hidden, false, 'guides remain visible after release');
        assert.equal(node('edit').captures.size, 0);
    }
    // Hysteresis holds an acquired guide at 9 CSS px, then releases at 12.
    begin();
    event('pointermove', 99, 101);
    assert.equal(image.ox, 90);
    event('pointermove', 104, 101);
    assert.equal(image.ox, 90);
    event('pointermove', 107, 101);
    assert.equal(image.ox, 114);
    assert.equal(node('snap-center-x').hidden, true);
    event('pointercancel');

    begin();
    event('pointermove', 99, 101);
    key('keydown');
    assert.equal(image.ox, 98, 'Alt releases snapping without moving the pointer');
    assert.equal(node('snap-center-x').hidden, true);
    key('keyup');
    assert.equal(image.ox, 90, 'releasing Alt reacquires the guide');
    node('snap').checked = false;
    node('snap').onchange();
    assert.equal(image.ox, 98, 'turning off snapping preserves the unsnapped pointer position');
    event('pointerup', 99, 101);
    assert.equal(image.ox, 98);
    assert.equal(node('snap-center-x').hidden, true);

    // Oversized images also align their center and far edges with the frame.
    begin(800, 1000);
    event('pointermove', -26, -24);
    assert.equal(image.ox, -160);
    assert.equal(image.oy, -140);
    event('pointerup', -26, -24);
    begin(800, 1000);
    event('pointermove', -106, -94);
    assert.equal(image.ox, -320);
    assert.equal(image.oy, -280);
    event('pointerup', -106, -94);

    // Threshold stays 6 CSS px when the editor is shown at panel resolution.
    begin();
    node('frame').clientWidth = 480;
    event('pointermove', 198, 202);
    assert.equal(image.ox, 98, '8 CSS px is outside the acquisition radius');
    event('pointercancel');
    begin();
    event('pointermove', 99, 101, { pointerId: 2 });
    assert.equal(image.ox, -100, 'another touch must not move the active drag');
    event('lostpointercapture');
    event('pointermove', 99, 101);
    assert.equal(image.ox, -100, 'capture loss ends the drag');

    // Rotation uses the rotated bounding box; saved/API coordinates match guides.
    begin();
    image.rot = 90;
    image.rawImg = { naturalWidth: 500, naturalHeight: 300 };
    editor.rotImage();
    event('pointermove', 99, 101);
    event('pointerup', 99, 101);
    editor.savePlace();
    const savedSnap = httpRequests.at(-1).body.placements;
    assert.equal(Object.values(savedSnap)[0].ox, 90);
    assert.equal(Object.values(savedSnap)[0].oy, 110);
    image.src = 'data:snapped';
    convert();
    await tick();
    assert.deepEqual(requests.at(-1).body.place, { rotate: 270, scale: 1, ox: 90, oy: 110 });
    requests.at(-1).resolve(result('snapped'));
    await tick();
    assert.equal(image.frameId, 'snapped');
    assert.equal(node('snap-center-x').hidden, false, 'conversion does not remove alignment feedback');
    node('bfill').onclick();
    assert.equal(node('snap-center-x').hidden, true, 'a different transform clears obsolete guides');
});
