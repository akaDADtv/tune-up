/*
Tune-Up
Copyright (C) 2026 akaDAD

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

/* Draws the test parts of the Tune-Up report from window.TU, which the
 * plug-in writes into the page: the Test buttons, the verdict, suggestions,
 * the last test, the charts and the list of changes between runs. */
(function () {
  'use strict';

  var TU = window.TU || {};
  var runs = TU.runs || [];
  var inObs = location.search.indexOf('inobs=1') >= 0;
  var hidden = {};
  (TU.hidden || []).forEach(function (h) {
    hidden[h.id] = true;
  });
  var sourceInfo = {};
  (TU.sources || []).forEach(function (s) {
    sourceInfo[s.id] = s;
  });
  var kept = {};
  var keptCards = {};
  (TU.kept || []).forEach(function (k) {
    if (k.id) kept[k.id] = true;
    if (k.key) keptCards[k.key] = true;
  });
  var speed = TU.speedUp > 0 ? { down: TU.speedDown, up: TU.speedUp } : null;
  /* Sharing results with akaDAD. Only there when this build has somewhere to send them. */
  var share = TU.share && /^https:\/\//.test(TU.share.url || '') ? TU.share : null;
  var sortKey = 'ms';
  var sortDown = true;
  var showAllScenes = false;

  function send(cmd, value) {
    if (window.tuSend) window.tuSend(cmd, value);
  }

  function esc(text) {
    return String(text == null ? '' : text)
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;');
  }

  function fix(value, places) {
    return Number(value || 0).toFixed(places);
  }

  function bytes(value) {
    if (value >= 1073741824) return fix(value / 1073741824, 2) + ' GB';
    if (value >= 1048576) return fix(value / 1048576, 1) + ' MB';
    return fix(value / 1024, 0) + ' KB';
  }

  function byId(id) {
    return document.getElementById(id);
  }

  function level(value, medium, high) {
    return value >= high ? 't-high' : value >= medium ? 't-medium' : '';
  }

  function pct(part, whole) {
    return whole > 0 ? (100 * part) / whole : 0;
  }

  /* ---------------------------------------------------------------- */
  /* Numbers for one run                                               */

  function summarize(run) {
    var scenes = run.scenes || [];
    var n = scenes.length || 1;
    var a = {
      pcCpu: 0, pcPeak: 0, obsCpu: 0, brCpu: 0, ram: 0, obsMem: 0, brMem: 0, fps: 0, ms: 0, msWorst: 0,
      frames: 0, missed: 0, encFrames: 0, skipped: 0, netFrames: 0, dropped: 0, mbps: 0,
      gpu: 0, gpuPeak: 0, gpuEnc: 0, vram: 0,
      havePc: scenes.length > 0, haveBr: scenes.length > 0, haveGpu: scenes.length > 0
    };
    scenes.forEach(function (s) {
      a.pcCpu += s.pcCpu;
      a.pcPeak = Math.max(a.pcPeak, s.pcPeak);
      a.obsCpu += s.obsCpu;
      a.brCpu += s.brCpu;
      a.ram += s.ram;
      a.obsMem = Math.max(a.obsMem, s.obsMem);
      a.brMem = Math.max(a.brMem, s.brMem);
      a.fps += s.fps;
      a.ms += s.ms;
      a.msWorst = Math.max(a.msWorst, s.ms);
      a.frames += s.frames;
      a.missed += s.missed;
      a.encFrames += s.encFrames || 0;
      a.skipped += s.skipped || 0;
      a.netFrames += s.netFrames || 0;
      a.dropped += s.dropped || 0;
      a.mbps += s.mbps || 0;
      a.havePc = a.havePc && s.havePc;
      a.haveBr = a.haveBr && s.haveBr;
      a.haveGpu = a.haveGpu && !!s.haveGpu;
      a.gpu += s.gpu || 0;
      a.gpuPeak = Math.max(a.gpuPeak, s.gpuPeak || 0);
      a.gpuEnc += s.gpuEnc || 0;
      a.vram = Math.max(a.vram, s.vram || 0);
    });
    ['pcCpu', 'obsCpu', 'brCpu', 'ram', 'fps', 'ms', 'mbps', 'gpu', 'gpuEnc'].forEach(function (k) {
      a[k] /= n;
    });
    a.missedPct = pct(a.missed, a.frames);
    a.budget = run.fps > 0 ? 1000 / run.fps : 0;
    a.live = !!run.live;
    a.skippedPct = a.live ? pct(a.skipped, a.encFrames) : null;
    a.droppedPct = a.live ? pct(a.dropped, a.netFrames) : null;
    a.mbpsLive = a.live ? a.mbps : null;
    a.uploadPct = a.live && speed ? Math.min(100, pct(a.mbps, speed.up)) : null;
    a.vramPct = a.haveGpu && run.vramTotal > 0 ? Math.min(100, pct(a.vram, run.vramTotal)) : null;
    a.obsMemPct = run.ramTotal > 0 ? pct(a.obsMem, run.ramTotal) : null;
    a.brMemPct = run.ramTotal > 0 && a.haveBr ? pct(a.brMem, run.ramTotal) : null;
    return a;
  }

  /* What was at its limit, and which OBS settings ease it. */
  function verdict(a) {
    var found = [];
    var drawShare = a.budget > 0 ? a.msWorst / a.budget : 0;
    if (a.missedPct >= 1 || drawShare >= 0.8) {
      found.push({
        name: 'Rendering',
        high: a.missedPct >= 5 || drawShare >= 1,
        text: 'OBS took up to ' + fix(a.msWorst, 1) + ' ms to draw a frame' +
          (a.budget ? ' of the ' + fix(a.budget, 1) + ' ms it has' : '') + ' and missed ' + fix(a.missedPct, 1) +
          '% of frames. In OBS, fewer filters and heavy sources' +
          (keptCards.video_scale ? ', or a lower frame rate,' : ', or a lower resolution or frame rate,') + ' reduce this.'
      });
    }
    if (a.haveGpu && a.gpuPeak >= 92) {
      found.push({
        name: 'Graphics card',
        high: a.gpuPeak >= 98,
        text: 'The graphics card peaked at ' + fix(a.gpuPeak, 0) + '%. A game takes most of that when one is running. ' +
          'In OBS, fewer filters and browser sources' +
          (keptCards.video_scale ? '' : ', a lower output resolution') + ' and a lower frame rate leave it more room.'
      });
    }
    if (a.vramPct !== null && a.vramPct >= 90) {
      found.push({
        name: 'Graphics memory',
        high: a.vramPct >= 97,
        text: 'The graphics card\'s memory was ' + fix(a.vramPct, 0) + '% full. In OBS, smaller images and videos, ' +
          'and unloading them when they aren\'t shown, free it up.'
      });
    }
    if ((a.havePc && a.pcPeak >= 92) || (a.skippedPct !== null && a.skippedPct >= 1)) {
      found.push({
        name: 'CPU',
        high: (a.skippedPct !== null && a.skippedPct >= 5) || a.pcPeak >= 98,
        text: 'The PC\'s CPU peaked at ' + fix(a.pcPeak, 0) + '%' +
          (a.skippedPct !== null ? ' and the encoder skipped ' + fix(a.skippedPct, 1) + '% of frames' : '') +
          '. In OBS, a hardware encoder or a faster encoder preset, or a lower frame rate, reduces this.'
      });
    }
    if (a.ram >= 90) {
      found.push({
        name: 'Memory',
        high: a.ram >= 95,
        text: 'The PC\'s memory was ' + fix(a.ram, 0) + '% full. In OBS, unloading images and closing videos ' +
          'when they aren\'t shown, and fewer browser sources, reduce this.'
      });
    }
    if ((a.droppedPct !== null && a.droppedPct >= 1) || (a.uploadPct !== null && a.uploadPct >= 80)) {
      found.push({
        name: 'Network',
        high: a.droppedPct !== null && a.droppedPct >= 5,
        text: 'The stream dropped ' + fix(a.droppedPct || 0, 1) + '% of frames' +
          (a.uploadPct !== null ? ' and used ' + fix(a.uploadPct, 0) + '% of your upload speed' : '') +
          '. In OBS, a lower video bitrate in Settings > Output reduces this.'
      });
    }
    return found;
  }

  function verdictWord(run) {
    var found = verdict(summarize(run));
    return found.length ? found[0].name : 'OK';
  }

  /* ---------------------------------------------------------------- */
  /* Test buttons                                                      */

  function estimateText() {
    var per = byId('per');
    var seconds = (TU.testScenes || 0) * ((per ? parseInt(per.value, 10) : TU.testSeconds) + (TU.settle || 0)) +
      (TU.browserJobs || 0) * (TU.browserJobSeconds || 0);
    return seconds < 90 ? seconds + ' seconds' : Math.round(seconds / 60) + ' minutes';
  }

  function drawTest() {
    var box = byId('tu-test');
    if (!box) return;
    if (!inObs) {
      box.innerHTML = '';
      return;
    }
    var choices = [[15, '15 seconds'], [30, '30 seconds'], [60, '1 minute'], [120, '2 minutes']];
    var options = choices.map(function (c) {
      return '<option value="' + c[0] + '"' + (c[0] === TU.testSeconds ? ' selected' : '') + '>' + c[1] + '</option>';
    }).join('');
    var empty = TU.emptyScenes > 0
      ? ' ' + TU.emptyScenes + ' empty ' + (TU.emptyScenes === 1 ? 'scene is' : 'scenes are') + ' skipped.'
      : '';
    var h = '<details class="sect" open><summary>Test</summary><div class="card">' +
      '<div class="btn3"><button id="speedBtn" class="plain3">Speed Test</button>' +
      '<button id="offlineBtn" class="plain3">Offline Test</button>' +
      '<button id="liveBtn" class="go3">Live Test</button></div>' +
      '<div class="advice">A test switches through your ' + (TU.testScenes || 0) + ' scenes and measures each one, ' +
      'about <b id="est"></b> in total.' + empty +
      (TU.browserJobs ? ' Then it loads each of your ' + TU.browserJobs + ' browser pages on its own, out of sight ' +
        'and silent, to see what each one costs.' : '') + '</div>' +
      '<div class="advice">Leave the PC alone until it finishes. Anything else you do on it is counted in the ' +
      'CPU numbers. Anything set to react to a scene change will run.</div>' +
      '<div class="rowline"><label class="per">Time per scene <select id="per">' + options + '</select></label>' +
      '<span class="dim" id="speedLine"></span></div>' +
      '<div id="busyNote" class="where"></div></div></details>';
    box.innerHTML = h;

    byId('est').textContent = estimateText();
    byId('speedLine').textContent = speed
      ? 'Speed test: ' + fix(speed.down, 0) + ' down \u00b7 ' + fix(speed.up, 0) + ' up'
      : 'Speed test not entered yet';
    byId('per').addEventListener('change', function () {
      TU.testSeconds = parseInt(this.value, 10);
      byId('est').textContent = estimateText();
      send('seconds', this.value);
    });
    if (TU.streaming || TU.recording) {
      byId('offlineBtn').disabled = true;
      byId('busyNote').textContent = 'Stop your stream or recording to run an Offline Test.';
    }
    if (!TU.testScenes) {
      byId('offlineBtn').disabled = true;
      byId('liveBtn').disabled = true;
    }
    byId('offlineBtn').addEventListener('click', function () {
      var button = this;
      if (button.disabled) return;
      askShare(function () {
        button.disabled = true;
        send('offline', byId('per').value);
      });
    });
    byId('speedBtn').addEventListener('click', speedWindow);
    byId('liveBtn').addEventListener('click', function () {
      askShare(liveWindow);
    });
  }

  /* ---------------------------------------------------------------- */
  /* Small windows                                                     */

  function openWindow(inner, kind) {
    var box = byId('tu-modal');
    box.innerHTML = '<div class="shade"><div class="win' + (kind ? ' ' + kind : '') + '">' + inner + '</div></div>';
    box.querySelector('.shade').addEventListener('click', function (ev) {
      if (ev.target === this) closeWindow();
    });
    var cancel = box.querySelector('.cancel');
    if (cancel) cancel.addEventListener('click', closeWindow);
  }

  function closeWindow() {
    var box = byId('tu-modal');
    var shade = box.querySelector('.shade');
    if (!shade || !shade.animate || calm) {
      box.innerHTML = '';
      return;
    }
    shade.animate([{ opacity: 1 }, { opacity: 0 }], { duration: 140, easing: 'cubic-bezier(.2,.8,.2,1)' })
      .onfinish = function () {
        if (shade.parentNode === box) box.innerHTML = '';
      };
  }

  /* Before the first test: ask once whether to share results with akaDAD.
   * Either answer carries on to the test that was asked for. */
  function askShare(next) {
    if (!share || share.asked) {
      next();
      return;
    }
    var tick = '<svg viewBox="0 0 16 16" width="14" height="14"><path d="M3 8.5l3.2 3.2L13 4.8" fill="none" ' +
      'stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"/></svg>';
    var lock = '<svg viewBox="0 0 16 16" width="14" height="14"><path d="M4.5 7V5a3.5 3.5 0 017 0v2" fill="none" ' +
      'stroke="currentColor" stroke-width="1.8" stroke-linecap="round"/><rect x="3" y="7" width="10" height="7" ' +
      'rx="1.8" fill="currentColor"/></svg>';
    var face = share.pic
      ? '<img class="face" src="' + esc(share.pic) + '" alt="akaDAD">'
      : '<div class="face none">DAD</div>';
    openWindow('<div class="shead">' + face + '<div><div class="wtitle">Share your results with Dad?</div>' +
      '<div class="advice">Hey, it\'s akaDAD. I made Tune-Up, and I want its suggestions to keep getting better. ' +
      'Share your test results with me and I can see what really helps on setups like yours.</div></div></div>' +
      '<div class="scols"><div><div class="sub">What I get</div><ul class="slist">' +
      '<li>' + tick + 'Your test numbers</li>' +
      '<li>' + tick + 'Your PC parts: processor, graphics card, memory</li>' +
      '<li>' + tick + 'Your OBS video settings</li>' +
      '<li>' + tick + 'Scene and source names</li>' +
      '<li>' + tick + 'What you changed between tests</li></ul></div>' +
      '<div class="never"><div class="sub">What I never get</div><ul class="slist">' +
      '<li>' + lock + 'No web addresses</li>' +
      '<li>' + lock + 'No stream keys</li>' +
      '<li>' + lock + 'No account names</li></ul></div></div>' +
      '<div class="advice">Your results go to a private folder of mine. I look at the big picture across ' +
      'everyone\'s tests, not at any one streamer.</div>' +
      '<div class="where">Saying yes shares every test from now on. You can turn it off any time in Settings, ' +
      'the gear at the top right.</div>' +
      '<div class="where">Tune-Up gives you a random ID number as a reference, and the results you send are ' +
      'anonymous.</div>' +
      '<div class="wbtns"><button id="shareNo" class="plain">No thanks</button>' +
      '<button id="shareYes" class="go">Share with Dad</button></div>', 'sharewin');
    function answer(yes) {
      share.asked = true;
      share.on = yes;
      send('share', yes ? '1' : '0');
      closeWindow();
      drawSettings();
      /* A moment for the answer to be saved before the next message goes. */
      setTimeout(next, 300);
    }
    byId('shareYes').addEventListener('click', function () { answer(true); });
    byId('shareNo').addEventListener('click', function () { answer(false); });
  }

  /* A copy of a value with any web address taken out, so none can be sent
   * even when one was typed into a scene or source name. */
  function scrub(value) {
    if (typeof value === 'string') return value.replace(/(?:https?:\/\/|www\.)\S+/gi, '[web address]');
    if (Array.isArray(value)) return value.map(scrub);
    if (value && typeof value === 'object') {
      var out = {};
      Object.keys(value).forEach(function (k) { out[k] = scrub(value[k]); });
      return out;
    }
    return value;
  }

  function sharedResult(run) {
    var at = runs.indexOf(run);
    var before = at > 0 ? runs[at - 1] : null;
    return scrub({
      format: 1,
      tuneup: TU.version,
      id: share.id,
      pc: TU.pc || {},
      speed: speed,
      changes: before ? changesBetween(before.snap, run.snap) : [],
      run: run
    });
  }

  /* Sends runs that were made while sharing was on and haven't gone yet. */
  function sendShared() {
    if (!share || !share.on || !share.id || !inObs || !window.fetch) return;
    var waiting = runs.filter(function (run) { return run.share && !run.sent; });
    (function nextRun() {
      var run = waiting.shift();
      if (!run || !share.on) return;
      window.fetch(share.url, {
        method: 'POST',
        mode: 'no-cors',
        headers: { 'Content-Type': 'text/plain;charset=utf-8' },
        body: JSON.stringify(sharedResult(run))
      }).then(function () {
        run.sent = true;
        send('sent', String(run.n));
        setTimeout(nextRun, 400);
      }).catch(function () { /* Tried again the next time Tune-Up opens. */ });
    })();
  }

  function speedWindow() {
    openWindow('<div class="wtitle">Speed test</div>' +
      '<div class="advice">Run a speed test in your browser, then enter the two results. You only need to do ' +
      'this once.</div><div><a id="openSpeed" class="link">Open Speedtest.net</a></div>' +
      '<div class="fields"><label>Download<span class="field"><input id="spDown" inputmode="decimal" value="' +
      (speed ? esc(speed.down) : '') + '"><i>Mbps</i></span></label>' +
      '<label>Upload<span class="field"><input id="spUp" inputmode="decimal" value="' +
      (speed ? esc(speed.up) : '') + '"><i>Mbps</i></span></label></div>' +
      '<div id="spNote" class="where"></div>' +
      '<div class="wbtns"><button class="plain cancel">Cancel</button><button id="spOk" class="go">Confirm</button></div>');
    byId('openSpeed').addEventListener('click', function () {
      send('openspeed', '1');
    });
    byId('spOk').addEventListener('click', function () {
      var down = parseFloat(byId('spDown').value);
      var up = parseFloat(byId('spUp').value);
      if (!(down > 0) || !(up > 0)) {
        byId('spNote').textContent = 'Enter both numbers, in Mbps.';
        return;
      }
      speed = { down: down, up: up };
      TU.speedDown = down;
      TU.speedUp = up;
      send('speed', down + ',' + up);
      closeWindow();
      drawAll();
    });
  }

  function liveWindow() {
    var already = TU.streaming;
    openWindow('<div class="wtitle">Before you start the live test</div><ul class="wlist">' +
      (already ? '<li>You are already live, so the test uses this stream.</li>'
        : '<li>Tune-Up will start your stream when you press Start test.</li>') +
      '<li>Change your stream title first so viewers know this is a test.</li>' +
      '<li>Don\'t change scenes, sources, or settings while the test runs.</li>' +
      '<li>Leave the PC alone until it finishes.</li>' +
      '<li>The test takes about ' + estimateText() + '.</li></ul>' +
      '<label class="check"><input type="checkbox" id="endStream" checked> End the stream when the test is done</label>' +
      '<div class="wbtns"><button class="plain cancel">Cancel</button><button id="liveOk" class="go">Start test</button></div>');
    byId('liveOk').addEventListener('click', function () {
      var end = byId('endStream').checked ? '1' : '0';
      var seconds = byId('per') ? byId('per').value : TU.testSeconds;
      closeWindow();
      send('live', seconds + ',' + end);
    });
  }

  /* ---------------------------------------------------------------- */
  /* Verdict and headline numbers                                      */

  function tile(value, label, cls) {
    return '<div class="stat"><div class="v ' + (cls || '') + '">' + value + '</div><div class="l">' + esc(label) +
      '</div></div>';
  }

  function drawVerdict() {
    var box = byId('tu-verdict');
    if (!box) return;
    if (!runs.length) {
      box.innerHTML = '';
      return;
    }
    var run = runs[runs.length - 1];
    var a = summarize(run);
    var found = verdict(a);
    var h;
    if (found.length) {
      var high = found.some(function (f) { return f.high; });
      h = '<div class="card ' + (high ? 'high' : 'medium') + '"><div class="row"><div class="title">Bottleneck: ' +
        esc(found.map(function (f) { return f.name; }).join(' and ')) + '</div><div class="tag ' +
        (high ? 't-high' : 't-medium') + '">' + (high ? 'High' : 'Medium') + '</div></div>';
      found.forEach(function (f) {
        h += '<div class="advice">' + esc(f.text) + '</div>';
      });
      h += '</div>';
    } else {
      h = '<div class="card good"><div class="title">Nothing was at its limit</div><div class="advice">Run ' + run.n +
        (a.live ? ', live' : ', offline') + ': OBS kept up in every scene it measured.' +
        (a.live ? '' : ' An offline test can\'t see the encoder or the network.') + '</div></div>';
    }
    h += '<div class="stats four">' +
      (a.havePc ? tile(fix(a.pcCpu, 0) + '%', 'CPU', level(a.pcPeak, 80, 92)) : tile(fix(a.obsCpu, 0) + '%', 'OBS CPU')) +
      (a.haveGpu ? tile(fix(a.gpu, 0) + '%', 'GPU', level(a.gpuPeak, 85, 95))
        : tile(fix(a.ms, 1), 'ms per frame', a.budget ? level(a.msWorst / a.budget, 0.5, 0.8) : '')) +
      tile(fix(a.ram, 0) + '%', 'RAM', level(a.ram, 85, 93)) +
      tile(a.mbpsLive === null ? '<span class="dim">\u2013</span>' : fix(a.mbpsLive, 1), 'Mbps stream') + '</div>';
    box.innerHTML = h;
  }

  /* ---------------------------------------------------------------- */
  /* Suggestions from the test                                         */

  function suggestionFor(info, cost) {
    var tips = [];
    var filters = ((info && info.filters) || []).filter(function (f) { return f.on; });
    if (filters.length) {
      var names = filters.map(function (f) {
        return f.name === f.kind ? f.name : f.name + ' (' + f.kind + ')';
      });
      tips.push('It has ' + filters.length + (filters.length === 1 ? ' filter' : ' filters') + ' turned on: ' +
        names.join(', ') + '. Each one runs on every frame.');
      var blur = filters.some(function (f) { return /blur/i.test(f.name + ' ' + f.kind); });
      if (blur)
        tips.push('Blur is one of the most expensive filters. Lower its size or strength, use a cheaper blur ' +
          'type if the filter has one, or blur only the part that needs it by putting the filter on a cropped copy.');
      else
        tips.push('Turn filters off one at a time and run the test again to see which one costs the most.');
    }
    var type = info ? info.type : cost.type;
    if (type === 'Browser')
      tips.push('For a browser source, lower its FPS or its width and height in its properties.');
    else if (type === 'Video Capture Device')
      tips.push('For a camera, a lower resolution or frame rate in its properties costs less to draw.');
    else if (type === 'Display Capture')
      tips.push('Display Capture is the most expensive capture type. Use Game Capture or Window Capture where they work.');
    else if (type === 'Media' || type === 'VLC Video')
      tips.push('For a video, a file closer to the size it is shown at costs less.');
    if (!tips.length) tips.push('Check whether it needs to be in every scene it is in, and at the size it is shown.');
    return tips;
  }

  function drawSuggestions() {
    var box = byId('tu-suggest');
    if (!box) return;
    box.innerHTML = '';
    if (!runs.length) return;
    var run = runs[runs.length - 1];
    var budget = run.fps > 0 ? 1000 / run.fps : 16.7;
    var bySource = {};
    (run.scenes || []).forEach(function (scene) {
      (scene.src || []).forEach(function (s) {
        if (hidden[s.id] || kept[s.id]) return;
        var ms = s.cpu + s.gpu;
        var item = bySource[s.id] || (bySource[s.id] = { id: s.id, name: s.name, type: s.type, worst: 0, scenes: [] });
        if (ms >= budget * 0.06) item.scenes.push(scene.name);
        item.worst = Math.max(item.worst, ms);
      });
    });
    var list = Object.keys(bySource).map(function (k) { return bySource[k]; })
      .filter(function (s) { return s.scenes.length > 0; })
      .sort(function (x, y) { return y.worst - x.worst; })
      .slice(0, 5);
    var h = '';
    list.forEach(function (s) {
      var info = sourceInfo[s.id];
      var share = s.worst / budget;
      var sev = share >= 0.25 ? 'high' : share >= 0.12 ? 'medium' : 'low';
      h += '<div class="card ' + sev + '"><div class="row"><div class="title" data-uuids="' + esc(s.id) +
        '" data-scenes="' + esc(s.scenes.join(', ')) + '"><a class="src">' + esc(info ? info.name : s.name) +
        '</a> costs up to ' + fix(s.worst, 2) + ' ms per frame</div><div class="right" data-uuids="' + esc(s.id) +
        '"><button class="keep" title="I won\'t change this. Leave it out of the suggestions.">Keep</button>' +
        '<div class="tag t-' + sev + '">' + sev + '</div></div></div><div class="advice">Measured in ' + s.scenes.length +
        (s.scenes.length === 1 ? ' scene' : ' scenes') + ' of run ' + run.n + ', out of ' + fix(budget, 1) +
        ' ms per frame.' + (info ? '' : ' This source is no longer in OBS.') + '</div>';
      if (info) {
        suggestionFor(info, s).forEach(function (tip) {
          h += '<div class="advice">' + esc(tip) + '</div>';
        });
      }
      h += '</div>';
    });
    browserRows(run).forEach(function (b) {
      var ids = b.ids.split(',');
      if (ids.every(function (id) { return kept[id]; })) return;
      var heavyCpu = b.cpu >= 2, heavyMem = b.mem >= 400 * 1048576;
      if (!heavyCpu && !heavyMem) return;
      var sev = b.cpu >= 5 || b.mem >= 800 * 1048576 ? 'medium' : 'low';
      h += '<div class="card ' + sev + '"><div class="row"><div class="title" data-uuids="' + esc(b.ids) +
        '"><a class="src">' + esc(b.name) + '</a> uses ' + fix(b.cpu, 1) + '% CPU and ' + bytes(b.mem) +
        ' on its own</div><div class="right" data-uuids="' + esc(b.ids) +
        '"><button class="keep" title="I won\'t change this. Leave it out of the suggestions.">Keep</button>' +
        '<div class="tag t-' + sev + '">' + sev + '</div></div></div><div class="advice">Measured by loading the page ' +
        'by itself in run ' + run.n + '.' + (ids.length > 1 ? ' ' + ids.length + ' browser sources load this same page, ' +
        'and each one costs this much again.' : '') + '</div><div class="advice">' +
        (heavyCpu ? 'For CPU: lower the source\'s FPS in its properties, and turn on "Shutdown source when not ' +
          'visible" so it only runs in scenes that show it. Pages with constant animation or video cost the most. ' : '') +
        (heavyMem ? 'For memory: shutting it down when it isn\'t visible frees this while other scenes are live.' : '') +
        '</div></div>';
    });
    box.innerHTML = h;
  }

  /* ---------------------------------------------------------------- */
  /* Last test                                                         */

  var COLUMNS = [
    ['name', 'Scene'], ['ms', 'Draw time'], ['missed', 'Frames missed'], ['obsCpu', 'OBS CPU'], ['pcCpu', 'PC CPU'], ['gpu', 'GPU'],
    ['top', 'Heaviest sources to draw (ms per frame)']
  ];

  function sceneSources(scene) {
    return (scene.src || []).filter(function (s) { return !hidden[s.id]; })
      .sort(function (x, y) { return y.cpu + y.gpu - (x.cpu + x.gpu); });
  }

  function hiddenWorst(run) {
    var worst = null;
    (run.scenes || []).forEach(function (scene) {
      var total = 0, any = false;
      (scene.src || []).forEach(function (s) {
        if (hidden[s.id]) {
          total += s.cpu + s.gpu;
          any = true;
        }
      });
      if (any && (!worst || total > worst.ms)) worst = { ms: total, scene: scene.name };
    });
    return worst;
  }

  /* The one-at-a-time pass: what each browser page costs by itself. */
  function browserRows(run) {
    return (run.browsers || []).filter(function (b) {
      return !b.ids.split(',').every(function (id) { return hidden[id]; });
    }).sort(function (x, y) { return y.cpu - x.cpu || y.mem - x.mem; });
  }

  function browserTable(run) {
    if (!run.browsersMeasured && !(run.browsers || []).length) return '';
    var rows = browserRows(run);
    if (!rows.length) return '';
    var h = '<div class="title" style="margin-top:14px">Browser sources, one at a time</div>' +
      '<div class="advice">Each page was loaded on its own, out of sight, to see what it adds. Small numbers can be ' +
      'off by a little, because everything else on the PC keeps running.' +
      (run.browsersMeasured ? '' : ' The test was stopped before every page was measured.') + '</div>' +
      '<table id="browserTable"><tr><th>Browser source</th><th>CPU</th><th>Memory</th></tr>';
    rows.forEach(function (b, i) {
      var copies = b.ids.split(',').length;
      h += '<tr' + (i >= 8 ? ' class="more"' : '') + '><td><span data-uuids="' + esc(b.ids) + '"><a class="src">' +
        esc(b.name) + '</a>' + (copies > 1 ? ' <span class="dim">and ' + (copies - 1) + ' more with the same page</span>' : '') +
        '</span></td><td class="' + level(b.cpu, 2, 5) + '">' + fix(b.cpu, 1) + '%</td><td class="' +
        level(b.mem, 400 * 1048576, 800 * 1048576) + '">' + bytes(b.mem) + '</td></tr>';
    });
    h += '</table>';
    if (rows.length > 8) h += '<button id="moreBrowsers" class="plain">Show all ' + rows.length + ' browser sources</button>';
    return h;
  }

  function drawLast() {
    var box = byId('tu-last');
    if (!box) return;
    var impact = byId('hiddenImpact');
    if (impact) impact.textContent = '';
    if (!runs.length) {
      box.innerHTML = '';
      return;
    }
    var wasOpen = !box.querySelector('details') || box.querySelector('details').open;
    var run = runs[runs.length - 1];
    var a = summarize(run);
    var scenes = (run.scenes || []).map(function (s) {
      var src = sceneSources(s);
      return {
        s: s, src: src, name: s.name.toLowerCase(), ms: s.ms, missed: pct(s.missed, s.frames), obsCpu: s.obsCpu,
        pcCpu: s.pcCpu, gpu: s.gpu || 0, top: src.length ? src[0].cpu + src[0].gpu : 0
      };
    });
    scenes.sort(function (x, y) {
      var u = x[sortKey], v = y[sortKey];
      var d = u < v ? -1 : u > v ? 1 : 0;
      return sortDown ? -d : d;
    });

    var h = '<details class="sect"' + (wasOpen ? ' open' : '') + '><summary>Last test</summary><div class="card">' +
      '<div class="title">' + (run.live ? 'Live test' : 'Offline test') + ' \u00b7 run ' + run.n + '</div>' +
      '<div class="advice">' + esc(run.when) + ' \u00b7 ' + scenes.length + (scenes.length === 1 ? ' scene' : ' scenes') +
      ' measured for ' + run.seconds + ' seconds each' +
      (run.skippedEmpty ? ' \u00b7 ' + run.skippedEmpty + ' empty ' + (run.skippedEmpty === 1 ? 'scene' : 'scenes') + ' skipped' : '') +
      (run.stopped ? ' \u00b7 stopped early, ' + (run.planned - scenes.length) + ' of ' + run.planned + ' scenes not measured' : '') +
      '</div><div class="stats">';
    if (a.havePc) h += tile(fix(a.pcCpu, 0) + '%', 'PC CPU, peak ' + fix(a.pcPeak, 0) + '%', level(a.pcPeak, 80, 92));
    h += tile(fix(a.obsCpu, 1) + '%', 'OBS CPU');
    if (a.haveGpu) {
      h += tile(fix(a.gpu, 0) + '%', 'Graphics card, peak ' + fix(a.gpuPeak, 0) + '%', level(a.gpuPeak, 85, 95));
      h += tile(fix(a.gpuEnc, 0) + '%', 'Graphics card video encoder');
      if (a.vramPct !== null) h += tile(fix(a.vramPct, 0) + '%', 'Graphics memory in use', level(a.vramPct, 85, 95));
    }
    if (a.haveBr) h += tile(fix(a.brCpu, 1) + '%', 'Browser sources and docks CPU');
    h += tile(fix(a.ram, 0) + '%', 'PC memory in use', level(a.ram, 85, 93));
    h += tile(bytes(a.obsMem), 'OBS memory');
    if (a.haveBr) h += tile(bytes(a.brMem), 'Browser sources and docks memory');
    h += tile(fix(a.fps, 1), 'FPS', run.fps > 0 && a.fps < run.fps - 1 ? 't-medium' : '');
    h += tile(fix(a.ms, 1), 'ms to draw a frame' + (a.budget ? ', of ' + fix(a.budget, 1) + ' available' : ''),
      a.budget ? level(a.msWorst / a.budget, 0.5, 0.8) : '');
    h += tile(fix(a.missedPct, 1) + '%', 'Frames missed (rendering lag)', level(a.missedPct, 1, 5));
    if (a.live) {
      h += tile(fix(a.skippedPct, 1) + '%', 'Frames skipped (encoder lag)', level(a.skippedPct, 1, 5));
      h += tile(fix(a.droppedPct, 1) + '%', 'Frames dropped (network)', level(a.droppedPct, 1, 5));
      h += tile(fix(a.mbps, 1), 'Mbps sent' + (a.uploadPct !== null ? ', ' + fix(a.uploadPct, 0) + '% of your upload' : ''),
        a.uploadPct !== null ? level(a.uploadPct, 70, 85) : '');
    }
    h += '</div>';

    var worst = hiddenWorst(run);
    if (worst) {
      h += '<div class="advice">Hidden sources: up to ' + fix(worst.ms, 2) + ' ms per frame, in ' + esc(worst.scene) + '.</div>';
      if (impact) impact.textContent = ' \u00b7 hidden sources cost up to ' + fix(worst.ms, 2) + ' ms per frame in the last test';
    }
    h += '<div class="advice">' + (a.live ? '' : 'Not measured in an offline test: the encoder and the network. ') +
      (a.haveGpu ? 'Graphics card use covers everything on the PC, not only OBS. ' : 'Graphics card use could not be read on this PC. ') +
      'Amber and red numbers are close to or at a limit. Browser sources do most of their work in separate helper ' +
      'programs, so their draw cost in the scene table is only part of what they use.</div>';
    h += browserTable(run);

    h += '<table id="sceneTable"><tr>';
    COLUMNS.forEach(function (c) {
      if (c[0] === 'pcCpu' && !a.havePc) return;
      if (c[0] === 'gpu' && !a.haveGpu) return;
      h += '<th class="sort" data-key="' + c[0] + '">' + esc(c[1]) +
        (sortKey === c[0] ? (sortDown ? ' \u25be' : ' \u25b4') : '') + '</th>';
    });
    h += '</tr>';
    scenes.forEach(function (row, i) {
      if (!showAllScenes && i >= 8) return;
      var s = row.s;
      h += '<tr><td>' + (s.uuid ? '<a class="scn" data-scene="' + esc(s.uuid) + '">' + esc(s.name) + '</a>' : esc(s.name)) +
        '</td><td class="' + (a.budget ? level(s.ms / a.budget, 0.5, 0.8) : '') + '">' + fix(s.ms, 1) + ' ms</td>' +
        '<td class="' + level(row.missed, 1, 5) + '">' + fix(row.missed, 1) + '%</td><td>' + fix(s.obsCpu, 1) + '%</td>';
      if (a.havePc) h += '<td class="' + level(s.pcPeak, 80, 92) + '">' + fix(s.pcCpu, 0) + '%</td>';
      if (a.haveGpu) h += '<td class="' + level(s.gpuPeak || 0, 85, 95) + '">' + fix(s.gpu, 0) + '%</td>';
      h += '<td>';
      var shown = 0;
      row.src.forEach(function (c) {
        var ms = c.cpu + c.gpu;
        if (shown >= 3 || ms < 0.05) return;
        h += (shown ? '<br>' : '') + '<span data-uuids="' + esc(c.id) + '" data-scenes="' + esc(s.name) +
          '"><a class="src">' + esc(c.name) + '</a> <span class="dim">' + fix(ms, 2) + '</span></span>';
        shown++;
      });
      if (!shown) h += '<span class="dim">nothing over 0.05</span>';
      h += '</td></tr>';
    });
    h += '</table>';
    if (!showAllScenes && scenes.length > 8)
      h += '<button id="moreScenes" class="plain">Show all ' + scenes.length + ' scenes</button>';
    h += '</div></details>';
    box.innerHTML = h;

    var moreB = byId('moreBrowsers');
    if (moreB) moreB.addEventListener('click', function () {
      byId('browserTable').className = 'all';
      moreB.style.display = 'none';
    });
    var more = byId('moreScenes');
    if (more) more.addEventListener('click', function () {
      showAllScenes = true;
      drawLast();
    });
    Array.prototype.forEach.call(box.querySelectorAll('th.sort'), function (th) {
      th.addEventListener('click', function () {
        var key = th.getAttribute('data-key');
        if (key === sortKey) sortDown = !sortDown;
        else {
          sortKey = key;
          sortDown = key !== 'name';
        }
        drawLast();
      });
    });
  }

  /* ---------------------------------------------------------------- */
  /* Changes between runs                                              */

  function sourceMap(snap) {
    var map = {};
    ((snap && snap.src) || []).forEach(function (s) {
      map[s.id] = s;
    });
    return map;
  }

  function changesBetween(before, after) {
    var out = [];
    if (!before || !after) return out;
    if (before.canvas !== after.canvas) out.push('Canvas changed from ' + before.canvas + ' to ' + after.canvas);
    if (before.output !== after.output) out.push('Output changed from ' + before.output + ' to ' + after.output);
    if (before.fps !== after.fps) out.push('Frame rate changed from ' + before.fps + ' to ' + after.fps + ' FPS');
    if (before.scale !== after.scale && before.scale && after.scale)
      out.push('Downscale filter changed from ' + before.scale + ' to ' + after.scale);
    if (before.encoder && after.encoder && before.encoder !== after.encoder)
      out.push('Encoder changed from ' + before.encoder + ' to ' + after.encoder);

    var a = sourceMap(before), b = sourceMap(after);
    var grouped = {};
    function group(text, name) {
      (grouped[text] || (grouped[text] = [])).push(name);
    }
    Object.keys(a).forEach(function (id) {
      if (!b[id]) group('Removed', a[id].n);
    });
    Object.keys(b).forEach(function (id) {
      var now = b[id], was = a[id];
      if (!was) {
        group('Added', now.n);
        return;
      }
      if (was.h !== now.h && was.h && now.h)
        group('"' + (now.hl || 'Stop when hidden') + '" turned ' + (now.h === 1 ? 'on' : 'off') + ' for', now.n);
      var wasF = {}, nowF = {};
      (was.f || []).forEach(function (f) { wasF[f.n] = f.on; });
      (now.f || []).forEach(function (f) { nowF[f.n] = f.on; });
      Object.keys(wasF).forEach(function (n) {
        if (!(n in nowF)) out.push('Filter "' + n + '" removed from ' + now.n);
        else if (wasF[n] && !nowF[n]) out.push('Filter "' + n + '" turned off on ' + now.n);
        else if (!wasF[n] && nowF[n]) out.push('Filter "' + n + '" turned on for ' + now.n);
      });
      Object.keys(nowF).forEach(function (n) {
        if (!(n in wasF)) out.push('Filter "' + n + '" added to ' + now.n);
      });
      if (was.w && now.w && (was.w !== now.w || was.ht !== now.ht))
        out.push(now.n + ' changed from ' + was.w + 'x' + was.ht + ' to ' + now.w + 'x' + now.ht);
      else if (was.fb > 0 && now.fb > 0 && was.fb !== now.fb)
        out.push(now.n + ': file replaced with a ' + (now.fb < was.fb ? 'smaller' : 'larger') + ' one');
      if (was.sc !== now.sc)
        out.push(now.n + ' is now in ' + now.sc + (now.sc === 1 ? ' scene' : ' scenes') + ' (was ' + was.sc + ')');
    });
    Object.keys(grouped).forEach(function (text) {
      var names = grouped[text];
      var shownNames = names.slice(0, 6).join(', ') + (names.length > 6 ? ' and ' + (names.length - 6) + ' more' : '');
      out.unshift(text === 'Removed' || text === 'Added'
        ? text + ': ' + shownNames
        : text + ' ' + shownNames);
    });
    return out;
  }

  function drawChanges() {
    var box = byId('tu-changes');
    if (!box) return;
    if (!runs.length) {
      box.innerHTML = '';
      return;
    }
    var shown = runs.slice(-8);
    var first = runs.length - shown.length;
    var h = '<h2>Changes before each run</h2><div class="card"><table class="chg">';
    shown.forEach(function (run, i) {
      var index = first + i;
      var list = index === 0 ? ['First run'] : changesBetween(runs[index - 1].snap, run.snap);
      if (!list.length) list = ['No changes found in OBS'];
      h += '<tr><td class="rn ' + (run.live ? 'livec' : 'offc') + '">' + run.n + '</td><td>' +
        list.map(esc).join('<br>') + '</td></tr>';
    });
    h += '</table></div>';
    box.innerHTML = h;
  }

  /* ---------------------------------------------------------------- */
  /* Charts                                                            */

  var SURFACE = '#181c23';

  function chart(title, series, shown, maxValue, note) {
    var W = 520, H = 210, L = 38, R = 12, T = 12, B = 30;
    var innerW = W - L - R, innerH = H - T - B;
    var count = shown.length;
    function x(i) {
      return count === 1 ? L + innerW / 2 : L + (innerW * i) / (count - 1);
    }
    function y(v) {
      return T + innerH - (innerH * Math.min(v, maxValue)) / maxValue;
    }
    var svg = '<svg viewBox="0 0 ' + W + ' ' + H + '" role="img" aria-label="' + esc(title) + '">';
    for (var g = 0; g <= 4; g++) {
      var gv = (maxValue * g) / 4;
      svg += '<line x1="' + L + '" x2="' + (W - R) + '" y1="' + y(gv) + '" y2="' + y(gv) + '" stroke="#232831"/>' +
        '<text x="' + (L - 6) + '" y="' + (y(gv) + 4) + '" text-anchor="end" class="ax">' + fix(gv, gv % 1 ? 1 : 0) + '%</text>';
    }
    shown.forEach(function (run, i) {
      var anchor = count > 1 && i === 0 ? 'start' : count > 1 && i === count - 1 ? 'end' : 'middle';
      var lx = anchor === 'start' ? x(i) - 8 : anchor === 'end' ? x(i) + 8 : x(i);
      svg += '<text x="' + lx + '" y="' + (H - 9) + '" text-anchor="' + anchor + '" class="ax ' +
        (run.live ? 'livec' : 'offc') + '">Run ' + run.n + '</text>';
    });
    series.forEach(function (s) {
      var path = '', pen = false, dots = '';
      s.values.forEach(function (v, i) {
        if (v === null || v === undefined) {
          pen = false;
          return;
        }
        path += (pen ? 'L' : 'M') + fix(x(i), 1) + ' ' + fix(y(v), 1) + ' ';
        pen = true;
        dots += '<circle cx="' + fix(x(i), 1) + '" cy="' + fix(y(v), 1) + '" r="4" fill="' + s.color + '" stroke="' +
          SURFACE + '" stroke-width="2"><title>' + esc(s.name) + ', run ' + shown[i].n + ': ' + fix(v, 1) + '%</title></circle>';
      });
      svg += '<path d="' + path + '" fill="none" stroke="' + s.color + '" stroke-width="2"' +
        (s.dashed ? ' stroke-dasharray="5 4"' : '') + '/>' + dots;
    });
    svg += '</svg>';
    var legend = '<div class="legend">';
    series.forEach(function (s) {
      var last = null;
      for (var i = s.values.length - 1; i >= 0 && last === null; i--)
        if (s.values[i] !== null && s.values[i] !== undefined) last = s.values[i];
      legend += '<span><i class="' + (s.dashed ? 'dash' : '') + '" style="border-color:' + s.color + '"></i>' +
        esc(s.name) + ' <b>' + (last === null ? '\u2013' : fix(last, 1) + '%') + '</b></span>';
    });
    legend += '</div>';
    return '<h2>' + esc(title) + '</h2><div class="card">' + svg + legend +
      (note ? '<div class="where">' + esc(note) + '</div>' : '') + '</div>';
  }

  function niceMax(values) {
    var top = 0;
    values.forEach(function (list) {
      list.forEach(function (v) {
        if (v !== null && v !== undefined) top = Math.max(top, v);
      });
    });
    var steps = [2, 5, 10, 20, 40, 60, 80, 100];
    for (var i = 0; i < steps.length; i++) if (top <= steps[i]) return steps[i];
    return 100;
  }

  function drawCharts() {
    var box = byId('tu-charts');
    if (!box) return;
    if (!runs.length) {
      box.innerHTML = '';
      return;
    }
    var shown = runs.slice(-8);
    var sums = shown.map(summarize);
    function col(key) {
      return sums.map(function (a) { return a[key]; });
    }
    var usage = [
      { name: 'CPU', color: '#338ced', values: sums.map(function (a) { return a.havePc ? a.pcCpu : a.obsCpu; }) },
      { name: 'GPU', color: '#e76624', values: sums.map(function (a) { return a.haveGpu ? a.gpu : null; }) },
      { name: 'RAM', color: '#00a888', values: col('ram') },
      { name: 'Upload used by stream', color: '#d28e05', values: col('uploadPct') },
      { name: 'Browser CPU', color: '#e24d8b', dashed: true, values: sums.map(function (a) { return a.haveBr ? a.brCpu : null; }) }
    ];
    var frames = [
      { name: 'Missed frames', color: '#338ced', values: col('missedPct') },
      { name: 'Skipped frames', color: '#e76624', values: col('skippedPct') },
      { name: 'Dropped frames', color: '#00a888', values: col('droppedPct') },
      { name: 'OBS memory (of RAM)', color: '#d28e05', values: col('obsMemPct') },
      { name: 'Browser memory (of RAM)', color: '#e24d8b', dashed: true, values: col('brMemPct') }
    ];
    var last = shown[shown.length - 1].n;
    box.innerHTML =
      chart('Usage across your test runs', usage, shown, 100,
        'The dashed line is the browser sources\' share of CPU. Values shown are from run ' + last +
        '. Green run labels are live tests, red are offline.') +
      chart('Frames and memory across your test runs', frames, shown, niceMax(frames.map(function (s) { return s.values; })),
        'The dashed line is the browser sources\' memory. Skipped and dropped frames and upload are only measured in a live test.');
  }

  /* ---------------------------------------------------------------- */
  /* Settings                                                          */

  function drawSettings() {
    var box = byId('tu-settings');
    var gear = byId('gear');
    if (!box || !gear) return;
    var pc = TU.pc || {};
    var h = '<div class="card"><div class="title">Settings</div>';

    h += '<div class="sub">This PC</div><table class="chg">' +
      '<tr><td>Processor</td><td class="r">' + esc(pc.cpu || 'Unknown') +
      (pc.cores ? ' \u00b7 ' + pc.cores + ' cores, ' + pc.threads + ' threads' : '') + '</td></tr>' +
      '<tr><td>Memory</td><td class="r">' + (pc.ram ? bytes(pc.ram) : 'Unknown') + '</td></tr>' +
      '<tr><td>Graphics card</td><td class="r">' + esc(pc.gpu || 'Unknown') +
      (pc.vram ? ' \u00b7 ' + bytes(pc.vram) : '') + '</td></tr>' +
      '<tr><td>Stream encoder in OBS</td><td class="r">' + esc(pc.encoder || 'Unknown') + '</td></tr></table>';

    h += '<div class="sub">Speed test (you entered)</div><table class="chg"><tr><td>Download and upload</td><td class="r">' +
      (speed ? fix(speed.down, 0) + ' down \u00b7 ' + fix(speed.up, 0) + ' up' : 'Not entered') + '</td></tr></table>';

    if (share) {
      h += '<div class="sub">Share results with <span class="aka">aka</span>DAD</div><div class="sharerow"><div class="advice">' +
        'Sends each test\'s results to akaDAD to make Tune-Up\'s suggestions more accurate. No web addresses, ' +
        'no stream keys, no account names.</div><button id="shareSw" class="sw' + (share.on ? ' on' : '') +
        '" role="switch" aria-checked="' + (share.on ? 'true' : 'false') + '" aria-label="Share results with akaDAD">' +
        '<i></i></button></div>';
    }

    h += '<div class="sub">Kept as is</div>';
    var keptList = TU.kept || [];
    if (!keptList.length)
      h += '<div class="advice">Nothing yet. Press Keep on anything you won\'t change, and Tune-Up stops suggesting it.</div>';
    else {
      h += '<table class="chg">';
      keptList.forEach(function (k) {
        h += '<tr><td>' + esc(k.name) + '</td><td class="r"><button class="plain unkeep" data-id="' + esc(k.id || '') +
          '" data-key="' + esc(k.key || '') + '">Stop keeping</button></td></tr>';
      });
      h += '</table>';
    }

    h += '<div class="sub">Saved runs</div>';
    if (!runs.length) h += '<div class="advice">No test has been run yet.</div>';
    else {
      h += '<table class="chg">';
      runs.slice().reverse().forEach(function (run) {
        var word = verdictWord(run);
        h += '<tr><td>' + run.n + ' \u00b7 ' + (run.live ? 'Live' : 'Offline') + ' \u00b7 ' + esc(run.when) +
          '</td><td class="r ' + (word === 'OK' ? 'on' : 't-medium') + '">' + esc(word) + '</td></tr>';
      });
      h += '</table>';
    }
    h += '</div>';
    box.innerHTML = h;
    var sw = byId('shareSw');
    if (sw) sw.addEventListener('click', function () {
      share.on = !share.on;
      share.asked = true;
      sw.classList.toggle('on', share.on);
      sw.setAttribute('aria-checked', share.on ? 'true' : 'false');
      send('share', share.on ? '1' : '0');
    });
  }

  /* ---------------------------------------------------------------- */

  /* "Changes before each run" goes in whichever column is shorter. */
  function placeChanges() {
    var left = byId('left'), right = byId('right'), changes = byId('tu-changes');
    if (!left || !right || !changes) return;
    right.insertBefore(changes, right.firstChild);
    if (right.offsetHeight > left.offsetHeight + changes.offsetHeight) left.appendChild(changes);
  }

  function drawAll() {
    drawTest();
    drawVerdict();
    drawSuggestions();
    drawLast();
    drawChanges();
    drawCharts();
    drawSettings();
    placeChanges();
  }

  document.addEventListener('click', function (ev) {
    var t = ev.target;
    if (!t || !t.classList) return;
    if (t.classList.contains('keep')) {
      var keepHolder = t.closest('[data-uuids]');
      if (keepHolder && keepHolder.getAttribute('data-uuids')) send('keep', keepHolder.getAttribute('data-uuids'));
      return;
    }
    if (t.classList.contains('keepcard')) {
      var keepCard = t.closest('[data-key]');
      if (keepCard) send('keepcard', keepCard.getAttribute('data-key'));
      return;
    }
    if (t.classList.contains('unkeep')) {
      if (t.getAttribute('data-id')) send('unkeep', t.getAttribute('data-id'));
      else if (t.getAttribute('data-key')) send('unkeepcard', t.getAttribute('data-key'));
      return;
    }
    if (t.classList.contains('scn')) {
      send('scene', t.getAttribute('data-scene'));
      return;
    }
    /* Keep the test parts in step when a source is hidden on the page. */
    if (t.classList.contains('hide')) {
      var holder = t.closest('[data-uuids]');
      if (holder) {
        holder.getAttribute('data-uuids').split(',').forEach(function (id) {
          hidden[id] = true;
        });
        setTimeout(function () {
          drawSuggestions();
          drawLast();
        }, 0);
      }
    }
  });

  /* Details sections open and close with a short slide instead of popping. */
  var calm = window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  document.addEventListener('click', function (ev) {
    var summary = ev.target && ev.target.closest ? ev.target.closest('details.more > summary') : null;
    if (!summary) return;
    var box = summary.parentNode;
    var body = box.querySelector('.dtext');
    if (!body || !body.animate || calm) return;
    ev.preventDefault();
    if (box.getAttribute('data-moving')) return;
    var opening = !box.open;
    if (opening) box.open = true;
    var full = body.scrollHeight + 'px';
    var frames = opening
      ? [{ height: '0px', opacity: 0 }, { height: full, opacity: 1 }]
      : [{ height: full, opacity: 1 }, { height: '0px', opacity: 0 }];
    box.setAttribute('data-moving', '1');
    var motion = body.animate(frames, { duration: opening ? 280 : 140, easing: 'cubic-bezier(.2,.8,.2,1)' });
    motion.onfinish = motion.oncancel = function () {
      box.removeAttribute('data-moving');
      if (!opening) box.open = false;
    };
  });

  var gearButton = byId('gear');
  if (gearButton) gearButton.addEventListener('click', function () {
    var box = byId('tu-settings');
    var opening = box.style.display !== 'block';
    if (!box.animate || calm) {
      box.style.display = opening ? 'block' : 'none';
      return;
    }
    if (opening) box.style.display = 'block';
    var frames = opening
      ? [{ opacity: 0, transform: 'translateY(-8px)' }, { opacity: 1, transform: 'none' }]
      : [{ opacity: 1, transform: 'none' }, { opacity: 0, transform: 'translateY(-8px)' }];
    var motion = box.animate(frames, { duration: opening ? 280 : 140, easing: 'cubic-bezier(.2,.8,.2,1)' });
    motion.onfinish = function () {
      if (!opening) box.style.display = 'none';
    };
  });

  drawAll();
  sendShared();
})();
