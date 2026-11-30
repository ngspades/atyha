// Unity wiring for the atyha core (UNTESTED: Unity was not available when
// this was written).
//
// * AtyhaLoop.Default becomes a loop pumped from a hidden MonoBehaviour's
//   Update(): every atyha callback (OnOffer, OnOpen, MakeOffer, logs) runs
//   on the main thread, and nothing needs threads (WebGL).
// * On WebGL, WebSockets go through the browser (AtyhaWebSocket.jslib) and
//   random bytes come from crypto.getRandomValues.

using System;
using Atyha.Crypto;
using Atyha.Transport;
using UnityEngine;

namespace Atyha.Unity
{
    public static class AtyhaUnity
    {
        /// <summary>the main-thread loop (also AtyhaLoop.Default)</summary>
        public static AtyhaLoop MainThreadLoop { get; private set; }

        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.SubsystemRegistration)]
        static void Init()
        {
            MainThreadLoop = new AtyhaLoop();
            MainThreadLoop.Error += Debug.LogException;
            AtyhaLoop.Default = MainThreadLoop;
#if UNITY_WEBGL && !UNITY_EDITOR
            WebSockets.Default = new WebGLWebSocketFactory();
            SecureRandom.Source = WebGLWebSocketFactory.FillRandom;
#endif
        }

        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.BeforeSceneLoad)]
        static void CreateRunner()
        {
            var go = new GameObject("atyha");
            go.hideFlags = HideFlags.HideInHierarchy;
            UnityEngine.Object.DontDestroyOnLoad(go);
            go.AddComponent<AtyhaRunner>();
        }
    }

    /// <summary>pumps AtyhaUnity.MainThreadLoop once a frame</summary>
    [AddComponentMenu("")]
    sealed class AtyhaRunner : MonoBehaviour
    {
        void Update()
        {
            var loop = AtyhaUnity.MainThreadLoop;
            if (loop != null) loop.Update();
        }
    }
}
