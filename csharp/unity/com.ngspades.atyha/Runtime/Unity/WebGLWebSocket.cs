// IWebSocketFactory for Unity WebGL: the browser's WebSocket through
// Plugins/WebGL/AtyhaWebSocket.jslib. UNTESTED (no Unity here).
// Callbacks arrive on the main thread (the only one on WebGL); the Nostr bus
// posts them to its loop anyway.

#if UNITY_WEBGL && !UNITY_EDITOR
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using AOT;
using Atyha.Transport;

namespace Atyha.Unity
{
    public sealed class WebGLWebSocketFactory : IWebSocketFactory
    {
        delegate void OpenCallback(int id);
        delegate void MessageCallback(int id, IntPtr utf8);
        delegate void CloseCallback(int id, IntPtr reasonUtf8);

        [DllImport("__Internal")] static extern void AtyhaWsInit(OpenCallback onOpen, MessageCallback onMessage, CloseCallback onClose);
        [DllImport("__Internal")] static extern int AtyhaWsConnect(string url);
        [DllImport("__Internal")] static extern void AtyhaWsSend(int id, string text);
        [DllImport("__Internal")] static extern void AtyhaWsClose(int id);
        [DllImport("__Internal")] static extern void AtyhaRandom(byte[] buffer, int length);

        static readonly Dictionary<int, Socket> sockets = new Dictionary<int, Socket>();
        static bool initialised;

        /// <summary>crypto.getRandomValues</summary>
        public static void FillRandom(byte[] buffer) { AtyhaRandom(buffer, buffer.Length); }

        public IWebSocket Connect(string url, IWebSocketHandler handler)
        {
            if (!initialised)
            {
                AtyhaWsInit(OnOpen, OnMessage, OnClose);
                initialised = true;
            }
            var s = new Socket { Handler = handler };
            s.Id = AtyhaWsConnect(url);
            sockets[s.Id] = s;
            return s;
        }

        [MonoPInvokeCallback(typeof(OpenCallback))]
        static void OnOpen(int id)
        {
            Socket s;
            if (!sockets.TryGetValue(id, out s)) return;
            s.Open = true;
            s.Handler.OnOpen();
        }

        [MonoPInvokeCallback(typeof(MessageCallback))]
        static void OnMessage(int id, IntPtr utf8)
        {
            Socket s;
            if (!sockets.TryGetValue(id, out s)) return;
            s.Handler.OnMessage(Marshal.PtrToStringUTF8(utf8));
        }

        [MonoPInvokeCallback(typeof(CloseCallback))]
        static void OnClose(int id, IntPtr reasonUtf8)
        {
            Socket s;
            if (!sockets.TryGetValue(id, out s)) return;
            sockets.Remove(id);
            s.Open = false;
            s.Handler.OnClose(reasonUtf8 == IntPtr.Zero ? "closed" : Marshal.PtrToStringUTF8(reasonUtf8));
        }

        sealed class Socket : IWebSocket
        {
            public int Id;
            public bool Open;
            public IWebSocketHandler Handler;

            public bool IsOpen { get { return Open; } }

            public void Send(string text) { if (Open) AtyhaWsSend(Id, text); }

            public void Close() { AtyhaWsClose(Id); }
        }
    }
}
#endif
