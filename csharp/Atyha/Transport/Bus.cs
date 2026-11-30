// The transport the session layer talks through: one room's topic. Every
// handler is invoked on the session's AtyhaLoop.

using System;
using System.Collections.Generic;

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

    /// <summary>An in-memory bus for tests: every bus made by one hub hears the others.</summary>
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

        readonly HashSet<Member> members = new HashSet<Member>();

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
    }
}
