// The transports the session layer talks through: a room's topic (IBus) and
// the directory topic (IDirBus, spec section 11). Every handler is invoked on
// the loop the bus was made with.

using System;
using System.Collections.Generic;
using System.Threading;
using Atyha.Crypto;
using Atyha.Json;

namespace Atyha.Transport
{
    public interface IBus
    {
        void Publish(Message message);
        void Close();
    }

    public sealed class BusHandlers
    {
        /// <summary>a new message of the topic (not one of ours)</summary>
        public Action<Message> Message;
        /// <summary>the first relay confirmed the subscription: messages published now will be heard</summary>
        public Action Ready;
        /// <summary>for logs: relay url and what happened</summary>
        public Action<string, string> Log;
    }

    /// <summary>makes a bus for a topic; it calls the handlers on the loop</summary>
    public delegate IBus BusFactory(string topic, BusHandlers handlers, AtyhaLoop loop);

    /// <summary>
    /// A directory bus (spec section 11): carries the content text of events of one topic, each signed by a key
    /// of its own. Publish may be called from any thread; it returns at once and the event goes out after its
    /// proof of work is mined (on the loop, in slices, so a frame is never blocked for long).
    /// </summary>
    public interface IDirBus
    {
        /// <summary>publishes content; powTarget is the NIP-13 target in bits (0: no proof, no nonce tag)</summary>
        void Publish(string content, int powTarget);
        /// <summary>stops receiving; events still being mined are published first (best effort)</summary>
        void Close();
    }

    /// <summary>
    /// What a directory bus implements as well when it can tell that its last events went out. A host that lists
    /// again right after Unlist waits for it, so that the gone goes before the new room (spec 11.4). With a bus
    /// that does not implement it, the new listing starts right after Close.
    /// </summary>
    public interface IDirBusFlush : IDirBus
    {
        /// <summary>
        /// Close, then closed runs on the loop, once: when the events published before it were handed to the relays,
        /// or given up. The first call to either Close counts; a later one runs closed too.
        /// </summary>
        void Close(Action closed);
    }

    /// <summary>What a directory bus hears: the content text, and the event it came in.</summary>
    public sealed class EventInfo
    {
        /// <summary>the event id, lower-case hex, verified against the event</summary>
        public string Id;
        /// <summary>the author's x-only public key, lower-case hex</summary>
        public string Pubkey;
        /// <summary>the event's created_at, seconds since the epoch</summary>
        public long CreatedAt;
        /// <summary>leading zero bits of Id</summary>
        public int Pow;
    }

    public sealed class DirHandlers
    {
        /// <summary>an event of the topic (not one of ours), with its content text</summary>
        public Action<string, EventInfo> Message;
        /// <summary>the first relay confirmed the subscription</summary>
        public Action Ready;
        /// <summary>for logs: relay url and what happened</summary>
        public Action<string, string> Log;
    }

    /// <summary>makes a directory bus for a topic; the handlers run on the loop</summary>
    public delegate IDirBus DirBusFactory(string topic, DirHandlers handlers, AtyhaLoop loop);

    /// <summary>An in-memory bus for tests: every bus made by one hub hears the others (room and directory alike).</summary>
    public sealed class MemoryHub
    {
        sealed class Member : IBus
        {
            public MemoryHub Hub;
            public string Topic;
            public BusHandlers Handlers;
            public AtyhaLoop Loop;

            public void Publish(Message message)
            {
                var text = message.ToString();
                List<Member> to;
                lock (Hub.members) to = new List<Member>(Hub.members);
                foreach (var m in to)
                {
                    if (m == this || m.Topic != Topic) continue;
                    var copy = Atyha.Message.Parse(text);
                    var target = m;
                    if (copy != null)
                        target.Loop.SetTimeout(1, () =>
                        {
                            bool alive;
                            lock (Hub.members) alive = Hub.members.Contains(target);
                            if (alive) target.Handlers.Message?.Invoke(copy);
                        });
                }
            }

            public void Close()
            {
                lock (Hub.members) Hub.members.Remove(this);
            }
        }

        sealed class DirMember : IDirBusFlush
        {
            public MemoryHub Hub;
            public string Topic;
            public DirHandlers Handlers;
            public AtyhaLoop Loop;
            public readonly byte[] Sk = Schnorr.NewSecretKey();
            public readonly string Pubkey;
            readonly List<Action> waiting = new List<Action>(); // told when the last events went out
            int pending;
            volatile bool closed;

            public DirMember() { Pubkey = Bytes.ToHex(Schnorr.PublicKey(Sk)); }

            public void Publish(string content, int powTarget)
            {
                Loop.Post(() =>
                {
                    if (closed) return;
                    long createdAt = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
                    var tags = new JsonArray { new JsonArray { "x", Topic } };
                    if (powTarget <= 0)
                    {
                        Deliver(Pow.EventId(Pubkey, createdAt, Protocol.Kind, tags, content), createdAt, content);
                        return;
                    }
                    pending++;
                    var miner = new PowMiner(Pubkey, createdAt, Topic, content, powTarget);
                    PowMiner.Run(Loop, miner, () =>
                    {
                        Deliver(miner.Id, createdAt, content);
                        pending--;
                        if (pending == 0) Flushed();
                    });
                });
            }

            void Deliver(string id, long createdAt, string content)
            {
                List<DirMember> to;
                lock (Hub.dirMembers) to = new List<DirMember>(Hub.dirMembers);
                foreach (var m in to)
                {
                    if (m == this || m.Topic != Topic) continue;
                    var target = m;
                    var info = new EventInfo { Id = id, Pubkey = Pubkey, CreatedAt = createdAt, Pow = Pow.LeadingZeroBits(id) };
                    target.Loop.SetTimeout(1, () =>
                    {
                        bool alive;
                        lock (Hub.dirMembers) alive = Hub.dirMembers.Contains(target);
                        if (alive) target.Handlers.Message?.Invoke(content, info);
                    });
                }
            }

            void Flushed()
            {
                var run = new List<Action>(waiting);
                waiting.Clear();
                foreach (var a in run) a();
            }

            public void Close() { Close(null); }

            public void Close(Action done)
            {
                // on the loop, after the publishes already posted (the way the Nostr bus orders them)
                Loop.Post(() =>
                {
                    closed = true;
                    lock (Hub.dirMembers) Hub.dirMembers.Remove(this);
                    if (done != null) waiting.Add(done);
                    if (pending == 0) Flushed();
                });
            }
        }

        readonly HashSet<Member> members = new HashSet<Member>();
        readonly HashSet<DirMember> dirMembers = new HashSet<DirMember>();

        public BusFactory Factory
        {
            get
            {
                return (topic, handlers, loop) =>
                {
                    var me = new Member { Hub = this, Topic = topic, Handlers = handlers, Loop = loop };
                    lock (members) members.Add(me);
                    loop.Post(() => handlers.Ready?.Invoke());
                    return me;
                };
            }
        }

        public DirBusFactory DirFactory
        {
            get
            {
                return (topic, handlers, loop) =>
                {
                    var me = new DirMember { Hub = this, Topic = topic, Handlers = handlers, Loop = loop };
                    lock (dirMembers) dirMembers.Add(me);
                    loop.Post(() => handlers.Ready?.Invoke());
                    return me;
                };
            }
        }
    }
}
