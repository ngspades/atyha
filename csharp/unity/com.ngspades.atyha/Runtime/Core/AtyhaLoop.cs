// The thread every atyha session runs on.
//
// All of a session's state (Host, Joiner, the Nostr bus) is touched only from
// inside AtyhaLoop.Update(): WebSocket callbacks and task completions are
// posted to the loop, timers fire from it, and every callback the application
// gave (OnOffer, OnOpen, MakeOffer, Log) is invoked from it. So the thread
// that calls Update() is the thread the application hears from:
//
//   * Unity: the package sets AtyhaLoop.Default to a loop pumped from a
//     MonoBehaviour's Update(), so callbacks arrive on the main thread, and
//     it works on WebGL, where there are no threads.
//   * elsewhere: AtyhaLoop.Default is a loop with its own background thread
//     (AtyhaLoop.StartThread); callbacks arrive on that thread.
//   * or make one with `new AtyhaLoop()` and call Update() from any loop of
//     your own (a game loop, a test), passing it in the options.

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Threading;

namespace Atyha
{
    /// <summary>A handle to cancel a timeout or an interval.</summary>
    public sealed class LoopTimer
    {
        internal long Due;
        internal readonly long Period; // 0: once
        internal readonly Action Action;
        internal volatile bool Cancelled;

        internal LoopTimer(long due, long period, Action action) { Due = due; Period = period; Action = action; }

        public void Cancel() { Cancelled = true; }
    }

    public sealed class AtyhaLoop : IDisposable
    {
        readonly object gate = new object();
        readonly Queue<Action> posted = new Queue<Action>();
        readonly List<LoopTimer> timers = new List<LoopTimer>();
        readonly Stopwatch clock = Stopwatch.StartNew();
        readonly AutoResetEvent wake = new AutoResetEvent(false);
        Thread thread;
        volatile bool disposed;

        /// <summary>an exception thrown by a callback (it does not stop the loop); Console.Error when nobody listens</summary>
        public event Action<Exception> Error;

        /// <summary>milliseconds since the loop was made (monotonic)</summary>
        public long NowMs { get { return clock.ElapsedMilliseconds; } }

        /// <summary>the thread that pumps this loop, when it has its own</summary>
        public Thread Thread { get { return thread; } }

        static AtyhaLoop defaultLoop;
        static readonly object defaultGate = new object();

        /// <summary>the loop used when the options name none; a background-thread loop unless set (the Unity package sets a main-thread one)</summary>
        public static AtyhaLoop Default
        {
            get
            {
                lock (defaultGate)
                {
                    if (defaultLoop == null) defaultLoop = StartThread("atyha");
                    return defaultLoop;
                }
            }
            set { lock (defaultGate) defaultLoop = value; }
        }

        /// <summary>a loop pumped by a background thread of its own</summary>
        public static AtyhaLoop StartThread(string name = "atyha")
        {
            var loop = new AtyhaLoop();
            loop.thread = new Thread(loop.Run) { IsBackground = true, Name = name };
            loop.thread.Start();
            return loop;
        }

        void Run()
        {
            while (!disposed)
            {
                Update();
                long wait = 250;
                lock (gate)
                {
                    if (posted.Count > 0) wait = 0;
                    long now = NowMs;
                    foreach (var t in timers) wait = Math.Min(wait, Math.Max(0, t.Due - now));
                }
                if (wait > 0) wake.WaitOne((int)wait);
            }
        }

        /// <summary>runs the action on the loop (soon; never inline). Safe from any thread.</summary>
        public void Post(Action action)
        {
            if (action == null) return;
            lock (gate) posted.Enqueue(action);
            wake.Set();
        }

        public LoopTimer SetTimeout(long ms, Action action) { return Add(new LoopTimer(NowMs + Math.Max(0, ms), 0, action)); }

        public LoopTimer SetInterval(long ms, Action action) { return Add(new LoopTimer(NowMs + Math.Max(1, ms), Math.Max(1, ms), action)); }

        LoopTimer Add(LoopTimer t)
        {
            lock (gate) timers.Add(t);
            wake.Set();
            return t;
        }

        /// <summary>runs what was posted and the timers that are due. Call it from the thread you want callbacks on.</summary>
        public void Update()
        {
            List<Action> now_;
            lock (gate)
            {
                if (posted.Count == 0 && timers.Count == 0) return;
                now_ = new List<Action>(posted);
                posted.Clear();
            }
            foreach (var a in now_) Invoke(a);

            var due = new List<LoopTimer>();
            lock (gate)
            {
                long now = NowMs;
                for (int i = timers.Count - 1; i >= 0; i--)
                {
                    var t = timers[i];
                    if (t.Cancelled) { timers.RemoveAt(i); continue; }
                    if (t.Due > now) continue;
                    due.Add(t);
                    if (t.Period > 0) t.Due = now + t.Period;
                    else timers.RemoveAt(i);
                }
            }
            due.Reverse(); // in the order they were set
            foreach (var t in due) if (!t.Cancelled) Invoke(t.Action);
        }

        void Invoke(Action a)
        {
            try
            {
                a();
            }
            catch (Exception e)
            {
                var h = Error;
                if (h != null) h(e);
                else Console.Error.WriteLine("atyha: " + e);
            }
        }

        public void Dispose()
        {
            disposed = true;
            wake.Set();
        }
    }
}
