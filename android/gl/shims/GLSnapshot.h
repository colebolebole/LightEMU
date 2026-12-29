#pragma once
/* The decoder asks for this only when it has a snapshot state, which LightEMU never gives it. */
namespace GLSnapshot { struct GLSnapshotState {
    template <class... A> unsigned createShader(A...) { return 0; }
    template <class... A> unsigned createProgram(A...) { return 0; }
    template <class... A> unsigned getProgramName(A...) { return 0; }
    template <class... A> void genBuffers(A...) {}
    template <class... A> void shaderString(A...) {}
}; }
