/* The gallery's models, in a process of their own: kept loaded while they are
 * used, and all their memory given back when it ends. It is handed pixels and
 * numbers, never a file of the user's.
 *
 * On stdin, one request after another: a letter, a 32-bit length, that many bytes.
 *	M	320*320*3 RGB		-> 320*320 bytes, how much each is the subject
 *	I	224*224*3 RGB		-> N floats, what is in the picture
 *	T	int64 word numbers	-> N floats, what the words mean
 *	L	nothing			-> one byte: the subject model is ready
 * On stdout: a 32-bit length and that many bytes; length 0 when it failed.
 * brain MASK.onnx IMAGE.onnx TEXT.onnx ("-": not there). Each is loaded when it
 * is first asked for. */
#define _GNU_SOURCE
#include <math.h>
#include <onnxruntime_c_api.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MASK 320
#define LOOK 224
static const OrtApi *ort;
static OrtEnv *env;
static OrtMemoryInfo *memory;
static OrtAllocator *alloc;
struct model { const char *path; OrtSession *session; char *in, *out; };

static int bad(OrtStatus *s) {
	if (!s) return 0;
	fprintf(stderr, "brain: %s\n", ort->GetErrorMessage(s));
	ort->ReleaseStatus(s);
	return 1;
}

/* Four: more of them wait on the small cores, and fewer are slower. */
static int threads(void) {
	cpu_set_t may;
	CPU_ZERO(&may);
	if (sched_getaffinity(0, sizeof(may), &may)) return 2;
	int n = CPU_COUNT(&may);
	return n > 4 ? 4 : n > 0 ? n : 1;
}

static int load(struct model *m) {
	if (m->session) return 1;
	if (strcmp(m->path, "-") == 0) return 0;
	OrtSessionOptions *o;
	if (bad(ort->CreateSessionOptions(&o))) return 0;
	int fail = bad(ort->SetIntraOpNumThreads(o, threads())) || bad(ort->SetInterOpNumThreads(o, 1)) ||
		bad(ort->AddSessionConfigEntry(o, "session.intra_op.allow_spinning", "0")) ||
		bad(ort->CreateSession(env, m->path, o, &m->session));
	ort->ReleaseSessionOptions(o);
	if (fail) { m->session = NULL; return 0; }
	if (!m->in && bad(ort->SessionGetInputName(m->session, 0, alloc, &m->in))) return 0;
	if (!m->out) {
		/* the numbers made for comparing, if the model gives several things */
		size_t outs = 0;
		if (bad(ort->SessionGetOutputCount(m->session, &outs))) return 0;
		for (size_t i = 0; i < outs; i++) {
			char *name;
			if (bad(ort->SessionGetOutputName(m->session, i, alloc, &name))) return 0;
			if (i == 0 || strstr(name, "embeds") || strcmp(name, "pooler_output") == 0) m->out = name;
		}
	}
	return 1;
}

static OrtValue *run(struct model *m, void *data, size_t bytes, const int64_t *dims, size_t nd,
		ONNXTensorElementDataType type, float **values, size_t *n) {
	OrtValue *in = NULL, *out = NULL;
	OrtTensorTypeAndShapeInfo *info = NULL;
	if (!load(m) || bad(ort->CreateTensorWithDataAsOrtValue(memory, data, bytes, dims, nd, type, &in))) return NULL;
	const char *ins[] = {m->in}, *outs[] = {m->out};
	const OrtValue *given[] = {in};
	int fail = bad(ort->Run(m->session, NULL, ins, given, 1, outs, 1, &out));
	ort->ReleaseValue(in);
	if (fail) return NULL;
	if (bad(ort->GetTensorTypeAndShape(out, &info)) || bad(ort->GetTensorShapeElementCount(info, n)) ||
			bad(ort->GetTensorMutableData(out, (void **)values))) { ort->ReleaseValue(out); return NULL; }
	ort->ReleaseTensorTypeAndShapeInfo(info);
	return out;
}

static void planes(const uint8_t *rgb, int side, float scale, const float *mean, const float *std, float *to) {
	for (int c = 0; c < 3; c++)
		for (int i = 0; i < side * side; i++)
			to[c * side * side + i] = (rgb[3 * i + c] / scale - mean[c]) / std[c];
}

static int put(const void *data, uint32_t n) {
	return fwrite(&n, 4, 1, stdout) == 1 && (!data || fwrite(data, 1, n, stdout) == n) && fflush(stdout) == 0;
}

static int subject(struct model *m, const uint8_t *rgb) {
	static float in[3 * MASK * MASK];
	static uint8_t mask[MASK * MASK];
	const float mean[] = {0.485f, 0.456f, 0.406f}, std[] = {0.229f, 0.224f, 0.225f};
	int top = 1;
	for (int i = 0; i < 3 * MASK * MASK; i++) if (rgb[i] > top) top = rgb[i];
	planes(rgb, MASK, (float)top, mean, std, in);
	const int64_t dims[] = {1, 3, MASK, MASK};
	float *v; size_t n;
	OrtValue *out = run(m, in, sizeof(in), dims, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &v, &n);
	if (!out || n < MASK * MASK) { if (out) ort->ReleaseValue(out); return put(NULL, 0); }
	float low = v[0], high = v[0];
	for (int i = 0; i < MASK * MASK; i++) { if (v[i] < low) low = v[i]; if (v[i] > high) high = v[i]; }
	/* nothing in it stands out: an empty mask, not noise made loud */
	float span = high - low;
	for (int i = 0; i < MASK * MASK; i++)
		mask[i] = span < 0.05f || !isfinite(v[i]) ? 0 : (uint8_t)(255.0f * (v[i] - low) / span + 0.5f);
	ort->ReleaseValue(out);
	return put(mask, sizeof(mask));
}

/* as one direction of length 1, so that likeness is a sum of products */
static int meaning(OrtValue *out, float *v, size_t n) {
	if (!out) return put(NULL, 0);
	double sum = 0;
	for (size_t i = 0; i < n; i++) sum += (double)v[i] * v[i];
	float by = sum > 0 ? (float)(1 / sqrt(sum)) : 0;
	for (size_t i = 0; i < n; i++) v[i] *= by;
	int ok = put(v, (uint32_t)(n * sizeof(float)));
	ort->ReleaseValue(out);
	return ok;
}

int main(int argc, char **argv) {
	if (argc != 4) return 2;
	struct model mask = {.path = argv[1]}, image = {.path = argv[2]}, text = {.path = argv[3]};
	ort = OrtGetApiBase()->GetApi(ORT_API_VERSION);
	if (!ort || bad(ort->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "brain", &env)) ||
			bad(ort->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memory)) ||
			bad(ort->GetAllocatorWithDefaultOptions(&alloc))) return 1;
	static uint8_t data[3 * MASK * MASK];
	static float in[3 * LOOK * LOOK];
	const float mean[] = {0.48145466f, 0.4578275f, 0.40821073f}, std[] = {0.26862954f, 0.26130258f, 0.27577711f};
	int what;
	uint32_t n;
	/* it makes way for whatever is on the screen */
	if (nice(5) == -1) { /* no matter */ }
	while ((what = getchar()) != EOF) {
		if (fread(&n, 4, 1, stdin) != 1 || n > sizeof(data) || fread(data, 1, n, stdin) != n) return 1;
		float *v = NULL; size_t count = 0;
		int ok;
		if (what == 'M' && n == 3 * MASK * MASK) ok = subject(&mask, data);
		else if (what == 'L' && n == 0) ok = load(&mask) ? put("y", 1) : put(NULL, 0);
		else if (what == 'I' && n == 3 * LOOK * LOOK) {
			planes(data, LOOK, 255.0f, mean, std, in);
			const int64_t dims[] = {1, 3, LOOK, LOOK};
			OrtValue *out = run(&image, in, sizeof(in), dims, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &v, &count);
			ok = meaning(out, v, count);
		} else if (what == 'T' && n && n % 8 == 0 && n <= 77 * 8) {
			const int64_t dims[] = {1, n / 8};
			OrtValue *out = run(&text, data, n, dims, 2, ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, &v, &count);
			ok = meaning(out, v, count);
		} else ok = put(NULL, 0);
		if (!ok) return 1;
	}
	return 0;
}
