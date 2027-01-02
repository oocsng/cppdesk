// Makes the film: screens (Chrome) > shots and frames (Blender) > light to picture (grade.py) > sound (sound.py) > video (ffmpeg).
//   node render.mjs screens                                  what the laptops show
//   node render.mjs build                                    the fifteen shots as .blend files
//   node render.mjs frames <folder> <width> <samples> [step]  every frame that is not there yet; 2 makes 30 a second, and a later 1 fills in the rest
//   node render.mjs sound                                    the music
//   node render.mjs video <folder> <width> <step> <result>   puts it together
// BLENDER is the program, FILM_TOOLS the folder that holds the big files: inter/ (font), samples/ (instruments), screens/, shots/ and the frames.
import { spawnSync } from 'node:child_process';
import { readdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = fileURLToPath(new URL('.', import.meta.url)), blender = process.env.BLENDER || 'D:/Blender/blender.exe', tools = process.env.FILM_TOOLS || 'D:/Blender/film', [what, ...args] = process.argv.slice(2);
const python = join(dirname(blender), '5.3/python/bin/python.exe'), env = { ...process.env, FILM_TOOLS: tools, TEMP: join(dirname(blender), 'tmp'), TMP: join(dirname(blender), 'tmp'), OPTIX_CACHE_PATH: join(dirname(blender), 'cache'), PYTHONDONTWRITEBYTECODE: '1' };
function run(program, args) {
  const r = spawnSync(program, args, { env, encoding: 'utf8', maxBuffer: 1 << 28 }), text = r.stdout + r.stderr;
  if (r.status || /^Traceback|^Error:/m.test(text)) { console.log(text.slice(-3000)); process.exit(1); }
  return text;
}
const film = (file, ...args) => run(blender, ['-b', '--factory-startup', ...(file ? [file] : []), '-P', join(here, 'film.py'), '--', ...args]);

if (what === 'screens') run('node', [join(here, 'screens.mjs'), join(tools, 'screens')]);
if (what === 'build') film('', 'build', ...args);
if (what === 'frames') {
  const [folder, width, samples, step = '1', ...only] = args;
  for (const f of readdirSync(join(tools, 'shots')).filter((f) => f.endsWith('.blend') && (!only.length || only.includes(f.slice(3, -6)))).sort()) { const a = Date.now(); film(join(tools, 'shots', f), 'render', join(tools, folder), width, samples, '0', step); console.log(f, Math.round((Date.now() - a) / 1000) + ' s'); }
}
if (what === 'sound') console.log(run(python, [join(here, 'sound.py'), tools]));
if (what === 'video') { const [folder, width, step, result] = args; console.log(run(python, [join(here, 'grade.py'), join(tools, folder), result, width, step, join(tools, 'sound.wav')]).trim()); }
