// The browser side of WebGLWebSocketFactory (UNTESTED: no Unity here).
// Text frames only. Strings handed to C# are malloc'd and freed after the
// callback returns (C# copies them).

var AtyhaWebSocketLib = {
  $atyhaWs: { sockets: {}, next: 1, onOpen: 0, onMessage: 0, onClose: 0 },

  $atyhaWsString: function (text) {
    var size = lengthBytesUTF8(text) + 1;
    var ptr = _malloc(size);
    stringToUTF8(text, ptr, size);
    return ptr;
  },

  $atyhaWsClosed__deps: ['$atyhaWsString'],
  $atyhaWsClosed: function (id, reason) {
    if (!atyhaWs.sockets[id]) return;
    delete atyhaWs.sockets[id];
    var ptr = atyhaWsString(reason || 'closed');
    try {
      {{{ makeDynCall('vii', 'atyhaWs.onClose') }}}(id, ptr);
    } finally {
      _free(ptr);
    }
  },

  AtyhaWsInit__deps: ['$atyhaWs'],
  AtyhaWsInit: function (onOpen, onMessage, onClose) {
    atyhaWs.onOpen = onOpen;
    atyhaWs.onMessage = onMessage;
    atyhaWs.onClose = onClose;
  },

  AtyhaWsConnect__deps: ['$atyhaWs', '$atyhaWsString', '$atyhaWsClosed'],
  AtyhaWsConnect: function (urlPtr) {
    var url = UTF8ToString(urlPtr);
    var id = atyhaWs.next++;
    var ws;
    try {
      ws = new WebSocket(url);
    } catch (e) {
      atyhaWs.sockets[id] = { ws: null };
      setTimeout(function () { atyhaWsClosed(id, 'cannot connect: ' + e); }, 0);
      return id;
    }
    atyhaWs.sockets[id] = { ws: ws };
    var timer = setTimeout(function () {
      if (ws.readyState !== 1) { try { ws.close(); } catch (e) {} atyhaWsClosed(id, 'connect timeout'); }
    }, 10000);
    ws.onopen = function () {
      clearTimeout(timer);
      if (!atyhaWs.sockets[id]) return;
      {{{ makeDynCall('vi', 'atyhaWs.onOpen') }}}(id);
    };
    ws.onmessage = function (e) {
      if (!atyhaWs.sockets[id] || typeof e.data !== 'string') return;
      var ptr = atyhaWsString(e.data);
      try {
        {{{ makeDynCall('vii', 'atyhaWs.onMessage') }}}(id, ptr);
      } finally {
        _free(ptr);
      }
    };
    ws.onclose = function (e) {
      clearTimeout(timer);
      atyhaWsClosed(id, 'closed ' + e.code);
    };
    ws.onerror = function () {};
    return id;
  },

  AtyhaWsSend__deps: ['$atyhaWs'],
  AtyhaWsSend: function (id, textPtr) {
    var s = atyhaWs.sockets[id];
    if (s && s.ws && s.ws.readyState === 1) s.ws.send(UTF8ToString(textPtr));
  },

  AtyhaWsClose__deps: ['$atyhaWs', '$atyhaWsClosed'],
  AtyhaWsClose: function (id) {
    var s = atyhaWs.sockets[id];
    if (!s) return;
    // queued sends go out before the close frame; report the close now
    if (s.ws) { try { s.ws.close(); } catch (e) {} }
    atyhaWsClosed(id, 'closed by us');
  },

  AtyhaRandom: function (ptr, length) {
    crypto.getRandomValues(HEAPU8.subarray(ptr, ptr + length));
  },
};

autoAddDeps(AtyhaWebSocketLib, '$atyhaWs');
mergeInto(LibraryManager.library, AtyhaWebSocketLib);
