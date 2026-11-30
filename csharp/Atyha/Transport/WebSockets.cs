// What the Nostr bus needs of a WebSocket, shaped like the browser's: text
// frames only. ClientWebSocketFactory is the System.Net.WebSockets one
// (desktop, mobile, IL2CPP); the Unity package adds a WebGL one (a .jslib).

using System;
using System.Net.WebSockets;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace Atyha.Transport
{
    /// <summary>Events of one socket. They may come from any thread; the bus posts them to its loop.</summary>
    public interface IWebSocketHandler
    {
        void OnOpen();
        void OnMessage(string text);
        /// <summary>the socket is closed (or never opened); called once, last</summary>
        void OnClose(string reason);
    }

    public interface IWebSocket
    {
        bool IsOpen { get; }
        /// <summary>queues a text frame; ignored unless open</summary>
        void Send(string text);
        void Close();
    }

    public interface IWebSocketFactory
    {
        /// <summary>starts connecting; the handler hears OnOpen, or OnClose when it fails</summary>
        IWebSocket Connect(string url, IWebSocketHandler handler);
    }

    public static class WebSockets
    {
        /// <summary>the factory used when NostrOptions names none (the Unity package sets the WebGL one there)</summary>
        public static IWebSocketFactory Default = new ClientWebSocketFactory();
    }

    /// <summary>System.Net.WebSockets.ClientWebSocket.</summary>
    public sealed class ClientWebSocketFactory : IWebSocketFactory
    {
        public int ConnectTimeoutMs = 10_000;

        public IWebSocket Connect(string url, IWebSocketHandler handler)
        {
            var s = new Socket(handler);
            s.Start(new Uri(url), ConnectTimeoutMs);
            return s;
        }

        sealed class Socket : IWebSocket
        {
            readonly ClientWebSocket ws = new ClientWebSocket();
            readonly CancellationTokenSource cts = new CancellationTokenSource();
            readonly IWebSocketHandler handler;
            readonly object sendGate = new object();
            Task sending = Task.CompletedTask;
            volatile bool open;
            volatile bool closing;
            int closedOnce;

            public Socket(IWebSocketHandler handler) { this.handler = handler; }

            public bool IsOpen { get { return open; } }

            public void Start(Uri uri, int timeoutMs)
            {
                Task.Run(async () =>
                {
                    string reason = "closed";
                    try
                    {
                        using (var connectCts = CancellationTokenSource.CreateLinkedTokenSource(cts.Token))
                        {
                            connectCts.CancelAfter(timeoutMs);
                            await ws.ConnectAsync(uri, connectCts.Token).ConfigureAwait(false);
                        }
                        open = true;
                        handler.OnOpen();
                        await Receive().ConfigureAwait(false);
                    }
                    catch (Exception e)
                    {
                        reason = e.GetType().Name + ": " + e.Message;
                    }
                    Closed(reason);
                });
            }

            async Task Receive()
            {
                var buffer = new byte[16 * 1024];
                var message = new System.IO.MemoryStream();
                while (ws.State == WebSocketState.Open)
                {
                    var r = await ws.ReceiveAsync(new ArraySegment<byte>(buffer), cts.Token).ConfigureAwait(false);
                    if (r.MessageType == WebSocketMessageType.Close) break;
                    message.Write(buffer, 0, r.Count);
                    if (message.Length > 1 << 20) break; // nothing atyha wants is that large
                    if (!r.EndOfMessage) continue;
                    if (r.MessageType == WebSocketMessageType.Text)
                        handler.OnMessage(Encoding.UTF8.GetString(message.GetBuffer(), 0, (int)message.Length));
                    message.SetLength(0);
                }
            }

            void Closed(string reason)
            {
                open = false;
                if (Interlocked.Exchange(ref closedOnce, 1) != 0) return;
                try { ws.Abort(); } catch { }
                try { ws.Dispose(); } catch { }
                handler.OnClose(reason);
            }

            public void Send(string text)
            {
                if (!open || closing) return;
                var bytes = Encoding.UTF8.GetBytes(text);
                lock (sendGate)
                {
                    // one SendAsync at a time, in order
                    sending = sending.ContinueWith(async _ =>
                    {
                        if (closedOnce != 0) return;
                        try
                        {
                            await ws.SendAsync(new ArraySegment<byte>(bytes), WebSocketMessageType.Text, true, cts.Token).ConfigureAwait(false);
                        }
                        catch (Exception)
                        {
                            cts.Cancel();
                        }
                    }, TaskScheduler.Default).Unwrap();
                }
            }

            /// <summary>closes after the frames already queued are sent</summary>
            public void Close()
            {
                if (closing) return;
                closing = true;
                lock (sendGate)
                {
                    sending = sending.ContinueWith(async _ =>
                    {
                        try
                        {
                            if (open)
                                using (var t = new CancellationTokenSource(2000))
                                    await ws.CloseOutputAsync(WebSocketCloseStatus.NormalClosure, "", t.Token).ConfigureAwait(false);
                        }
                        catch { }
                        cts.Cancel();
                        Closed("closed by us");
                    }, TaskScheduler.Default).Unwrap();
                }
            }
        }
    }
}
