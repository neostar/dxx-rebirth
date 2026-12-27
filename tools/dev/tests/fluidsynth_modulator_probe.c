/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

/*
 * Used by fluidsynth_test.sh: writes a small SoundFont to argv[1] whose
 * preset and instrument zones hold modulators with destinations outside
 * FluidSynth's generator array (63 to 255, CVE-2026-111123, #88), then loads
 * it and plays a note with FluidSynth's synthesizer into a buffer (no audio
 * driver, so nothing sounds).  A valid modulator (pan) comes with them.
 * Exits 0 when the note was heard in the buffer.
 */

#include <fluidsynth.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct buffer
{
	unsigned char data[8192];
	size_t size;
};

static void put(struct buffer *const b, const void *const p, const size_t n)
{
	if (b->size + n > sizeof(b->data))
		abort();
	memcpy(b->data + b->size, p, n);
	b->size += n;
}

static void put16(struct buffer *const b, const unsigned v)
{
	const unsigned char c[2] = {v & 0xff, (v >> 8) & 0xff};
	put(b, c, sizeof(c));
}

static void put32(struct buffer *const b, const unsigned long v)
{
	put16(b, v & 0xffff);
	put16(b, (v >> 16) & 0xffff);
}

static void put_name(struct buffer *const b, const char *const name)
{
	char field[20] = {0};
	snprintf(field, sizeof(field), "%s", name);
	put(b, field, sizeof(field));
}

/* Appends chunk `id` holding body, padded to an even size. */
static void chunk(struct buffer *const out, const char *const id, const struct buffer *const body)
{
	put(out, id, 4);
	put32(out, body->size);
	put(out, body->data, body->size);
	if (body->size & 1)
		put(out, "", 1);
}

/* A LIST chunk of form `form`. */
static void list(struct buffer *const out, const char *const form, const struct buffer *const body)
{
	struct buffer l = {0};
	put(&l, form, 4);
	put(&l, body->data, body->size);
	chunk(out, "LIST", &l);
}

/* A pmod or imod chunk: modulators driven by CC 1, then the terminal. */
static void modulators(struct buffer *const out, const char *const id)
{
	static const unsigned destinations[] = {17 /* pan */, 63, 64, 128, 255};
	struct buffer b = {0};
	for (size_t i = 0; i < sizeof(destinations) / sizeof(destinations[0]); ++i)
	{
		put16(&b, 0x0081); /* source: MIDI CC 1 */
		put16(&b, destinations[i]);
		put16(&b, 100); /* amount */
		put16(&b, 0);   /* no amount source */
		put16(&b, 0);   /* linear */
	}
	put(&b, "\0\0\0\0\0\0\0\0\0\0", 10);
	chunk(out, id, &b);
}

/* A zone list: pbag or ibag (one zone and the terminal). */
static void bags(struct buffer *const out, const char *const id)
{
	struct buffer b = {0};
	put16(&b, 0);
	put16(&b, 0);
	put16(&b, 1); /* the terminal: after the one generator */
	put16(&b, 5); /* and the five modulators */
	chunk(out, id, &b);
}

static void generators(struct buffer *const out, const char *const id, const unsigned oper)
{
	struct buffer b = {0};
	put16(&b, oper);
	put16(&b, 0);
	put32(&b, 0);
	chunk(out, id, &b);
}

static void write_soundfont(const char *const path)
{
	struct buffer info = {0}, sdta = {0}, pdta = {0}, body = {0}, riff = {0};

	put16(&body, 2);
	put16(&body, 1);
	chunk(&info, "ifil", &body);
	body = (struct buffer){0};
	put(&body, "EMU8000", 8);
	chunk(&info, "isng", &body);
	body = (struct buffer){0};
	put(&body, "probe", 6);
	chunk(&info, "INAM", &body);

	/* A square wave, 1000 samples, then the 46 zero samples the format asks. */
	body = (struct buffer){0};
	for (unsigned i = 0; i < 1000; ++i)
		put16(&body, (i / 50) % 2 ? 16000 : 0x10000 - 16000);
	for (unsigned i = 0; i < 46; ++i)
		put16(&body, 0);
	chunk(&sdta, "smpl", &body);

	body = (struct buffer){0};
	put_name(&body, "probe");
	put16(&body, 0); /* preset */
	put16(&body, 0); /* bank */
	put16(&body, 0); /* first zone */
	put32(&body, 0);
	put32(&body, 0);
	put32(&body, 0);
	put_name(&body, "EOP");
	put16(&body, 0);
	put16(&body, 0);
	put16(&body, 1);
	put32(&body, 0);
	put32(&body, 0);
	put32(&body, 0);
	chunk(&pdta, "phdr", &body);
	bags(&pdta, "pbag");
	modulators(&pdta, "pmod");
	generators(&pdta, "pgen", 41 /* instrument */);
	body = (struct buffer){0};
	put_name(&body, "probe");
	put16(&body, 0);
	put_name(&body, "EOI");
	put16(&body, 1);
	chunk(&pdta, "inst", &body);
	bags(&pdta, "ibag");
	modulators(&pdta, "imod");
	generators(&pdta, "igen", 53 /* sampleID */);
	body = (struct buffer){0};
	put_name(&body, "square");
	put32(&body, 0);    /* start */
	put32(&body, 1000); /* end */
	put32(&body, 100);  /* loop start */
	put32(&body, 900);  /* loop end */
	put32(&body, 44100);
	put(&body, "\x3c\0", 2); /* middle C, no correction */
	put16(&body, 0);
	put16(&body, 1); /* mono */
	put_name(&body, "EOS");
	for (unsigned i = 0; i < 26; ++i)
		put(&body, "", 1);
	chunk(&pdta, "shdr", &body);

	body = (struct buffer){0};
	put(&body, "sfbk", 4);
	list(&body, "INFO", &info);
	list(&body, "sdta", &sdta);
	list(&body, "pdta", &pdta);
	chunk(&riff, "RIFF", &body);

	FILE *const f = fopen(path, "wb");
	if (!f || fwrite(riff.data, 1, riff.size, f) != riff.size || fclose(f) != 0)
	{
		fprintf(stderr, "probe: cannot write %s\n", path);
		exit(2);
	}
}

/* The loudest sample of the next 4096 frames. */
static float render(fluid_synth_t *const synth)
{
	static float left[4096], right[4096];
	if (fluid_synth_write_float(synth, 4096, left, 0, 1, right, 0, 1) != FLUID_OK)
		exit(2);
	float peak = 0;
	for (size_t i = 0; i < 4096; ++i)
	{
		const float l = left[i] < 0 ? -left[i] : left[i];
		if (l > peak)
			peak = l;
	}
	return peak;
}

int main(const int argc, char **const argv)
{
	if (argc != 2)
		return 2;
	write_soundfont(argv[1]);
	printf("probe: FluidSynth %s\n", fluid_version_str());
	fflush(stdout);
	fluid_settings_t *const settings = new_fluid_settings();
	fluid_synth_t *const synth = new_fluid_synth(settings);
	if (!synth || fluid_synth_sfload(synth, argv[1], 1) == FLUID_FAILED)
	{
		fprintf(stderr, "probe: cannot load %s\n", argv[1]);
		return 2;
	}
	if (fluid_synth_noteon(synth, 0, 60, 127) != FLUID_OK)
	{
		fprintf(stderr, "probe: no voice for the note\n");
		return 2;
	}
	float peak = render(synth);
	/* A change of CC 1 runs fluid_voice_modulate over every modulator. */
	fluid_synth_cc(synth, 0, 1, 127);
	const float after = render(synth);
	if (after > peak)
		peak = after;
	fluid_synth_noteoff(synth, 0, 60);
	delete_fluid_synth(synth);
	delete_fluid_settings(settings);
	if (!(peak > 0.001f))
	{
		fprintf(stderr, "probe: the note rendered silence\n");
		return 1;
	}
	printf("probe: loaded and played\n");
	return 0;
}
