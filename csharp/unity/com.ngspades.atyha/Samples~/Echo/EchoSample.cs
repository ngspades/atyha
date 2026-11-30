// The atyha echo contract in Unity (UNTESTED: no Unity here). Put this on
// any GameObject. Host: shows the code and answers "x" on reliable with
// "echo x", and sends bytes back on the unreliable channel. Join: type the
// code and the password, sends "hi" and 3 bytes, shows what comes back.
// Interoperates with ts/tools/peer.ts and Atyha.Echo (app "atyha-example").

using System.Collections.Generic;
using System.Text;
using Atyha;
using Atyha.Json;
using Atyha.WebRtc;
using UnityEngine;

namespace Atyha.Samples
{
    public sealed class EchoSample : MonoBehaviour
    {
        public string App = "atyha-example";

        string code = "", password = "", status = "";
        readonly List<string> lines = new List<string>();
        Host host;
        readonly List<UnityPeer> peers = new List<UnityPeer>();

        void Say(string line) { lines.Add(line); if (lines.Count > 20) lines.RemoveAt(0); Debug.Log("atyha echo: " + line); }

        void OnGUI()
        {
            GUILayout.BeginArea(new Rect(10, 10, Mathf.Min(Screen.width - 20, 480), Screen.height - 20));
            GUILayout.Label("atyha echo (" + App + ")");
            GUILayout.BeginHorizontal();
            GUILayout.Label("code", GUILayout.Width(70));
            code = GUILayout.TextField(code);
            GUILayout.EndHorizontal();
            GUILayout.BeginHorizontal();
            GUILayout.Label("password", GUILayout.Width(70));
            password = GUILayout.TextField(password);
            GUILayout.EndHorizontal();
            GUILayout.BeginHorizontal();
            GUI.enabled = host == null;
            if (GUILayout.Button("Host")) StartHost();
            if (GUILayout.Button("Join")) Join();
            GUI.enabled = true;
            GUILayout.EndHorizontal();
            GUILayout.Label(status);
            foreach (var l in lines) GUILayout.Label(l);
            GUILayout.EndArea();
        }

        void StartHost()
        {
            host = UnityPeers.HostPeers(new HostOptions
            {
                App = App,
                Password = password,
                Meta = new JsonObject { { "name", "unity echo host" } },
                OnOpen = () => { code = host.DisplayCode; status = "CODE " + host.DisplayCode; Say(status); },
                Log = l => Debug.Log("atyha: " + l),
            }, peer =>
            {
                peers.Add(peer);
                Say("PEER " + (peer.Meta != null ? peer.Meta.ToString() : "null"));
                // com.unity.webrtc does not tell text from binary: reliable is treated as text here
                peer.Reliable.OnMessage = bytes => peer.Reliable.Send("echo " + Encoding.UTF8.GetString(bytes));
                peer.Unreliable.OnMessage = bytes => peer.Unreliable.Send(bytes);
            });
            status = "opening the room...";
        }

        async void Join()
        {
            status = "joining...";
            try
            {
                var peer = await UnityPeers.JoinPeerAsync(new JoinOptions
                {
                    App = App,
                    Code = code,
                    Password = password,
                    Meta = new JsonObject { { "player", "unity echo joiner" } },
                    Log = l => Debug.Log("atyha: " + l),
                });
                peers.Add(peer);
                Say("CONNECTED " + (peer.Meta != null ? peer.Meta.ToString() : "null"));
                peer.Reliable.OnMessage = bytes => Say("RELIABLE " + Encoding.UTF8.GetString(bytes));
                peer.Unreliable.OnMessage = bytes => Say("UNRELIABLE " + string.Join(",", bytes));
                peer.Reliable.Send("hi");
                peer.Unreliable.Send(new byte[] { 1, 2, 3 });
                status = "connected";
            }
            catch (JoinException e)
            {
                status = "FAILED " + e.CodeName + " " + e.Message;
                Say(status);
            }
            catch (System.Exception e)
            {
                status = "FAILED " + e.Message;
                Say(status);
            }
        }

        void OnDestroy()
        {
            if (host != null) host.Close();
            foreach (var p in peers) p.Close();
        }
    }
}
