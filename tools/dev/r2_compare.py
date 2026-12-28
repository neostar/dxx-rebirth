# R2, trace fidelity: compare the GL replay of a trace with the game that
# recorded it, frame by frame (r2.sh runs it; docs/agents/game-data.md).
#
#   r2_compare.py frames --run-output OUT --last LAST [--first-file F]
#                        GAME REPLAY
#   r2_compare.py records GAME REPLAY FRAME
#
# frames: GAME is the run's frame hash log, REPLAY the replay's
# RTRACE_GAME_LOG, OUT the run's output with the recorder's exit note, and
# LAST the last frame the recording asked for.  A frame's global index is
# its place among GAME's frame lines, its section headers left out, and the
# index of REPLAY's line.  Every frame is compared, by size and hash.  Exit
# 0 when all are equal; 1 when one differs, naming the first and writing its
# global index to F; 2 when the run cannot be judged: a log missing or
# malformed, frame counts that are not the recording's, no demo frame, or a
# recording that did not last the whole run.
#
# records: GAME and REPLAY hold one "FRAME RECORD HASH CALL" line per draw,
# clear and present (common/render/record_hashes.h).  Names the first record
# of FRAME after which the two differ: exit 1; 0 when they are all equal; 2
# when either has no record of FRAME.
import re
import sys

import framehash_diff

NOTE = re.compile(r'DXX_DBG_TRACE: recorded frames ([0-9]+)-([0-9]+) of [0-9]+-[0-9]+')
# What in the run's output says the trace is not the whole run's.
# The last four are run.sh's and no-window.sh's failures: r1.sh ignores a
# demo run's status, which is TERM's.
BAD_OUTPUT = ('DXX_DBG_TRACE: recording ended:', 'killing it', 'no-window.sh:', 'crash report',
	'hidden run', 'stderr')
RECORD = re.compile(r'([0-9]+) ([0-9]+) ([0-9a-f]{16}) (.+)')
DEMO = '# demo playback'


def lines_of(path):
	with open(path, encoding='utf-8', errors='replace') as f:
		return f.read().split('\n')


def recorded_frames(path, last):
	"""The number of frames the run's recorder says the trace holds."""
	notes = []
	for line in lines_of(path):
		for bad in BAD_OUTPUT:
			if bad in line:
				raise ValueError(f'{path}: {line}')
		if m := NOTE.search(line):
			notes.append((int(m[1]), int(m[2])))
	if not notes:
		raise ValueError(f'{path}: no recorder exit note: the game did not end by itself, or recorded nothing')
	if len(notes) != 1:
		raise ValueError(f'{path}: {len(notes)} recorder exit notes')
	first, end = notes[0]
	if first != 0:
		raise ValueError(f'{path}: the recording starts at frame {first}, not 0')
	if end >= last:
		raise ValueError(f'{path}: the recording reached its last frame, {last}: the run may go on past the trace')
	return end + 1


def game_frames(path):
	"""The game log's frames in global order, each (header, index in the
	section, size and hash)."""
	frames = []
	for header, section in framehash_diff.parse(path):
		for i, line in enumerate(section):
			index, rest = line.split(' ', 1)
			if int(index) != i:
				raise ValueError(f"{path}: section '{header}' is not numbered from 0 without gaps")
			frames.append((header, i, rest))
	return frames


def replay_frames(path):
	"""The replay log's size and hash of each frame, by global index."""
	lines = lines_of(path)
	if lines[-1] == '':
		lines.pop()
	frames = []
	for n, line in enumerate(lines, 1):
		if not framehash_diff.FRAME.fullmatch(line):
			raise ValueError(f'{path}:{n}: not a frame line')
		index, rest = line.split(' ', 1)
		if int(index) != n - 1:
			raise ValueError(f'{path}:{n}: frame {index} where frame {n - 1} belongs')
		frames.append(rest)
	return frames


def compare_frames(run_output, last, first_file, game_log, replay_log):
	recorded = recorded_frames(run_output, last)
	game = game_frames(game_log)
	replay = replay_frames(replay_log)
	if not len(game) == recorded == len(replay):
		raise ValueError(f'the game presented {len(game)} frames, the trace records {recorded}, the replay gave {len(replay)}')
	demo = sum(header.startswith(DEMO) for header, _, _ in game)
	if not demo:
		raise ValueError(f'{game_log}: no demo frame')
	differ = [i for i, ((_, _, a), b) in enumerate(zip(game, replay)) if a != b]
	line = f'R2: {len(game) - len(differ)}/{len(game)} frames identical'
	if not differ:
		print(f"{line} ({demo} of the demo's)")
		return 0
	i = differ[0]
	header, index, _ = game[i]
	print(f"{line}; first difference: frame {i} (section '{header}', frame {index})")
	if first_file:
		with open(first_file, 'w', encoding='ascii') as f:
			f.write(f'{i}\n')
	return 1


def records_of(path, frame):
	"""The (hash, call) of each record of frame in a record hash file."""
	records = []
	for n, line in enumerate(lines_of(path), 1):
		if not line:
			continue
		m = RECORD.fullmatch(line)
		if not m:
			raise ValueError(f'{path}:{n}: not a record hash line')
		if int(m[1]) == frame:
			if int(m[2]) != len(records):
				raise ValueError(f'{path}:{n}: record {m[2]} where record {len(records)} belongs')
			records.append((m[3], m[4]))
	if not records:
		raise ValueError(f'{path}: no record of frame {frame}')
	return records


def compare_records(game_file, replay_file, frame):
	game, replay = records_of(game_file, frame), records_of(replay_file, frame)
	for i in range(max(len(game), len(replay))):
		a = game[i] if i < len(game) else (None, 'nothing')
		b = replay[i] if i < len(replay) else (None, 'nothing')
		if a != b:
			call = a[1] if a[1] == b[1] else f'{a[1]}; the replay: {b[1]}'
			print(f'R2: first differing record: frame {frame}, record {i} ({call})')
			return 1
	print(f'R2: all {len(game)} records of frame {frame} are equal')
	return 0


def main(argv):
	usage = f'usage: {argv[0]} frames --run-output OUT --last LAST [--first-file F] GAME REPLAY | records GAME REPLAY FRAME'
	try:
		if len(argv) == 5 and argv[1] == 'records' and argv[4].isdigit():
			return compare_records(argv[2], argv[3], int(argv[4]))
		if len(argv) > 1 and argv[1] == 'frames':
			options, rest = {}, argv[2:]
			while len(rest) > 2 and rest[0] in ('--run-output', '--last', '--first-file'):
				options[rest[0]], rest = rest[1], rest[2:]
			if len(rest) == 2 and '--run-output' in options and options.get('--last', '').isdigit():
				return compare_frames(options['--run-output'], int(options['--last']),
					options.get('--first-file'), *rest)
	except (OSError, ValueError) as e:
		print(f'r2_compare: {e}', file=sys.stderr)
		return 2
	print(usage, file=sys.stderr)
	return 2


if __name__ == '__main__':
	sys.exit(main(sys.argv))
