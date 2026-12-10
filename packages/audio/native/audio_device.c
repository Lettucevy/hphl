#include <windows.h>
#include <mmsystem.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT
#endif

#define BUFFER_COUNT 8
#define SAMPLES_PER_BUFFER 1024

static HWAVEOUT g_hWaveOut = NULL;
static WAVEHDR g_waveHeaders[BUFFER_COUNT];
static int16_t* g_bufferData[BUFFER_COUNT];
static int g_currentBuffer = 0;
static int g_initialized = 0;
static int g_sampleRate = 44100;
static int g_channels = 2;
static int g_queuedFrames = 0;

EXPORT int Hphl_Audio_Init(int sampleRate, int channels) {
    if (g_initialized) {
        return 1;
    }
    if (sampleRate <= 0) sampleRate = 44100;
    if (channels <= 0) channels = 2;
    g_sampleRate = sampleRate;
    g_channels = channels;

    WAVEFORMATEX wfx;
    ZeroMemory(&wfx, sizeof(WAVEFORMATEX));
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = (WORD)channels;
    wfx.nSamplesPerSec = (DWORD)sampleRate;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = (WORD)(wfx.nChannels * (wfx.wBitsPerSample / 8));
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
    wfx.cbSize = 0;

    MMRESULT res = waveOutOpen(&g_hWaveOut, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
    if (res != MMSYSERR_NOERROR) {
        g_hWaveOut = NULL;
        return 0;
    }

    int bufBytes = SAMPLES_PER_BUFFER * wfx.nBlockAlign;
    for (int i = 0; i < BUFFER_COUNT; i++) {
        g_bufferData[i] = (int16_t*)malloc(bufBytes);
        if (g_bufferData[i]) {
            ZeroMemory(g_bufferData[i], bufBytes);
        }

        ZeroMemory(&g_waveHeaders[i], sizeof(WAVEHDR));
        g_waveHeaders[i].lpData = (LPSTR)g_bufferData[i];
        g_waveHeaders[i].dwBufferLength = bufBytes;
        g_waveHeaders[i].dwFlags = 0;

        waveOutPrepareHeader(g_hWaveOut, &g_waveHeaders[i], sizeof(WAVEHDR));
    }

    g_currentBuffer = 0;
    g_initialized = 1;
    g_queuedFrames = 0;
    return 1;
}

EXPORT int Hphl_Audio_Write(const int16_t* pcm16, int frameCount) {
    if (!g_initialized || !g_hWaveOut || !pcm16 || frameCount <= 0) {
        return 0;
    }

    WAVEHDR* hdr = &g_waveHeaders[g_currentBuffer];
    if (hdr->dwFlags & WHDR_PREPARED) {
        if (hdr->dwFlags & WHDR_DONE) {
            waveOutUnprepareHeader(g_hWaveOut, hdr, sizeof(WAVEHDR));
        }
    }

    int bytesToWrite = frameCount * g_channels * (int)sizeof(int16_t);
    int maxBytes = SAMPLES_PER_BUFFER * g_channels * (int)sizeof(int16_t);
    if (bytesToWrite > maxBytes) {
        bytesToWrite = maxBytes;
        frameCount = SAMPLES_PER_BUFFER;
    }

    if (g_bufferData[g_currentBuffer]) {
        memcpy(g_bufferData[g_currentBuffer], pcm16, bytesToWrite);
    }
    hdr->lpData = (LPSTR)g_bufferData[g_currentBuffer];
    hdr->dwBufferLength = bytesToWrite;
    hdr->dwFlags = 0;

    waveOutPrepareHeader(g_hWaveOut, hdr, sizeof(WAVEHDR));
    waveOutWrite(g_hWaveOut, hdr, sizeof(WAVEHDR));

    g_currentBuffer = (g_currentBuffer + 1) % BUFFER_COUNT;
    g_queuedFrames += frameCount;
    return frameCount;
}

EXPORT int Hphl_Audio_IsActive(void) {
    return g_initialized && (g_hWaveOut != NULL);
}

EXPORT int Hphl_Audio_GetQueuedFrames(void) {
    return g_queuedFrames;
}

EXPORT void Hphl_Audio_Shutdown(void) {
    if (!g_initialized) return;

    if (g_hWaveOut) {
        waveOutReset(g_hWaveOut);
        for (int i = 0; i < BUFFER_COUNT; i++) {
            if (g_waveHeaders[i].dwFlags & WHDR_PREPARED) {
                waveOutUnprepareHeader(g_hWaveOut, &g_waveHeaders[i], sizeof(WAVEHDR));
            }
            if (g_bufferData[i]) {
                free(g_bufferData[i]);
                g_bufferData[i] = NULL;
            }
        }
        waveOutClose(g_hWaveOut);
        g_hWaveOut = NULL;
    }
    g_initialized = 0;
    g_queuedFrames = 0;
}
