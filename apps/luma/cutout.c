// One image per process. Only fixed-size pixels cross the boundary.
// The model path is the app's bundled U2NETP, never a user-selected file.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <onnxruntime_c_api.h>

enum { SIDE = 320, N = SIDE * SIDE };
static unsigned char rgb[N * 3], alpha[N];
static float input[N * 3];
static const OrtApi *ort;

static void check(OrtStatus *error) {
    if (error) {
        fprintf(stderr, "%s\n", ort->GetErrorMessage(error));
        ort->ReleaseStatus(error);
        exit(1);
    }
}

int main(int argc, char **argv) {
    if (argc != 2 || fread(rgb, 1, sizeof(rgb), stdin) != sizeof(rgb)) return 2;
    const float mean[] = {0.485f, 0.456f, 0.406f}, std[] = {0.229f, 0.224f, 0.225f};
    int brightest = 1;
    for (int i = 0; i < N*3; i++) if (rgb[i] > brightest) brightest = rgb[i];
    for (int c = 0; c < 3; c++)
        for (int i = 0; i < N; i++)
            input[c*N+i] = (rgb[3*i+c] / (float)brightest - mean[c]) / std[c];

    ort = OrtGetApiBase()->GetApi(ORT_API_VERSION);
    if (!ort) return 1;
    OrtEnv *env;
    OrtSessionOptions *opts;
    OrtSession *session;
    OrtAllocator *alloc;
    OrtMemoryInfo *memory;
    OrtValue *tensor, *mask = NULL;
    char *in, *out;
    check(ort->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "cutout", &env));
    check(ort->CreateSessionOptions(&opts));
    check(ort->SetIntraOpNumThreads(opts, 4));
    check(ort->SetInterOpNumThreads(opts, 1));
    check(ort->CreateSession(env, argv[1], opts, &session));
    check(ort->GetAllocatorWithDefaultOptions(&alloc));
    check(ort->SessionGetInputName(session, 0, alloc, &in));
    check(ort->SessionGetOutputName(session, 0, alloc, &out));
    check(ort->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memory));
    const int64_t dims[] = {1, 3, SIDE, SIDE};
    check(ort->CreateTensorWithDataAsOrtValue(memory, input, sizeof(input), dims, 4,
                                              ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &tensor));
    const char *inputs[] = {in}, *outputs[] = {out};
    const OrtValue *values[] = {tensor};
    check(ort->Run(session, NULL, inputs, values, 1, outputs, 1, &mask));
    OrtTensorTypeAndShapeInfo *info;
    size_t size;
    ONNXTensorElementDataType type;
    check(ort->GetTensorTypeAndShape(mask, &info));
    check(ort->GetTensorShapeElementCount(info, &size));
    check(ort->GetTensorElementType(info, &type));
    if (size != N || type != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) return 1;
    void *data;
    check(ort->GetTensorMutableData(mask, &data));
    float *p = data, low = p[0], high = p[0];
    for (int i = 0; i < N; i++) {
        if (!isfinite(p[i])) return 1;
        if (p[i] < low) low = p[i];
        if (p[i] > high) high = p[i];
    }
    if (high-low < 0.05f) return 3;
    for (int i = 0; i < N; i++)
        alpha[i] = (unsigned char)(255.0f * (p[i]-low) / (high-low) + 0.5f);
    ort->ReleaseTensorTypeAndShapeInfo(info);
    ort->ReleaseValue(mask);
    ort->ReleaseValue(tensor);
    ort->ReleaseMemoryInfo(memory);
    check(ort->AllocatorFree(alloc, in));
    check(ort->AllocatorFree(alloc, out));
    ort->ReleaseSession(session);
    ort->ReleaseSessionOptions(opts);
    ort->ReleaseEnv(env);
    return fwrite(alpha, 1, N, stdout) == N ? 0 : 1;
}
