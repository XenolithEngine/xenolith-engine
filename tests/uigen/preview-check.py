#!/usr/bin/env python3
"""Check deterministic preview publication and separation from product output."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
binary = Path(sys.argv[1]) if len(sys.argv) > 1 else root / 'utils/xluigen/stappler-build/x86_64-unknown-linux-gnu/debug/cc/xluigen'
checks = 0


def check(value, name):
    global checks
    checks += 1
    if not value:
        raise AssertionError(name)
    print('[ OK ] ' + name, flush=True)


def run(project, output, *args):
    return subprocess.run([str(binary), 'preview', str(project / 'project.json'), '--out', str(output), *args], capture_output=True, timeout=30)


def files(output):
    return {p.relative_to(output).as_posix(): p.read_bytes() for p in output.rglob('*') if p.is_file() and not p.name.endswith('.lock')}


with tempfile.TemporaryDirectory(prefix='xluigen-preview-') as temporary:
    directory = Path(temporary)
    source = directory / 'source'
    shutil.copytree(root / 'utils/xluigen/fixtures/minimal', source)
    output = directory / 'out'
    first = run(source, output)
    check(first.returncode == 0, 'preview CLI succeeds')
    initial = files(output)
    check({'index.html', 'runtime.js', 'demo-actions.js', 'project.json', 'minimal-preview.outputs.json'} <= initial.keys(), 'self-contained entry and shared runtime')
    descriptor = json.loads(initial['project.json'])
    check([p['id'] for p in descriptor['pages']] == ['home', 'form', 'confirm'], 'stable page descriptors')
    check(descriptor['pages'][2]['mount'] == 'workspace' and descriptor['pages'][2]['capture'] == 'modal', 'overlay policies preserved')
    clean = initial['minimal-preview.assets/pages/home.html']
    notes = initial['minimal-preview.assets/pages/home.notes.html']
    check(b'REVIEW_ONLY_SENTINEL' not in clean and b'id="review-note"' not in clean, 'annotations removed from product DOM')
    check(b'REVIEW_ONLY_SENTINEL' in notes, 'notes retained outside product frame')
    check(b'<head><meta' in clean and b'</style></head><body' in clean, 'canonical document head is complete')
    check(initial['minimal-preview.assets/review/RobotoFlex.ttf'] == (source / 'RobotoFlex.ttf').read_bytes(), 'review font bytes preserved')
    check(initial['minimal-preview.assets/resources/RobotoFlex.ttf'] == (source / 'RobotoFlex.ttf').read_bytes(), 'product font bytes preserved')
    check(b'/' + str(source).encode() not in b''.join(initial.values()), 'no checkout path in preview output')
    second = directory / 'second'
    check(run(source, second).returncode == 0 and files(second) == initial, 'output independent of destination')
    times = {name: (output / name).stat().st_mtime_ns for name in initial}
    check(run(source, output).returncode == 0 and all((output / name).stat().st_mtime_ns == stamp for name, stamp in times.items()), 'no-op preview preserves timestamps')
    (output / 'unrelated.txt').write_text('keep')
    check(run(source, output).returncode == 0 and (output / 'unrelated.txt').read_text() == 'keep', 'unrelated output retained')
    html = source / 'home.html'
    html.write_text(html.read_text().replace('REVIEW_ONLY_SENTINEL', 'REVISED_REVIEW_SENTINEL'))
    check(run(source, output).returncode == 0 and (output / 'minimal-preview.assets/pages/home.html').read_bytes() == clean, 'annotation edit leaves clean product unchanged')
    check(b'REVISED_REVIEW_SENTINEL' in (output / 'minimal-preview.assets/pages/home.notes.html').read_bytes(), 'annotation edit updates notes')
    good = files(output)
    (source / 'product.css').write_text('main { box-shadow: none; }')
    failed = run(source, output, '--diagnostics', 'json')
    check(failed.returncode == 1 and isinstance(json.loads(failed.stderr), list), 'invalid product yields JSON diagnostics')
    check(files(output) == good, 'invalid product preserves previous preview')
    missing = directory / 'absent'
    check(run(source, missing).returncode == 1 and not missing.exists(), 'validation precedes creating output')
    shutil.copyfile(root / 'utils/xluigen/fixtures/minimal/product.css', source / 'product.css')
    collision = directory / 'collision'
    collision.mkdir()
    (collision / 'index.html').write_text('unowned')
    check(run(source, collision).returncode == 74 and (collision / 'index.html').read_text() == 'unowned', 'unowned entry file is protected')
    other = directory / 'other'
    shutil.copytree(source, other)
    manifest = json.loads((other / 'project.json').read_text())
    manifest['unit'] = 'another'
    (other / 'project.json').write_text(json.dumps(manifest))
    check(run(other, output).returncode == 74, 'overlapping preview ownership refused')
    check(run(source, directory / 'unused', '--depfile', 'preview.d').returncode == 64, 'preview rejects compiler depfile option')
    (output / 'redirect').symlink_to(directory / 'second', target_is_directory=True)
    check(run(source, output).returncode == 74, 'output symlinks refused')
    (output / 'redirect').unlink()
    (source / 'demo.js').write_text("xluigen.registerAction('form.apply', () => true);\n")
    html.write_text(html.read_text().replace('</head>', '<script src="demo.js" data-xl-review></script></head>'))
    check(run(source, output).returncode == 0, 'explicit review action handler exported')
    check((output / 'minimal-preview.assets/review/demo.js').read_bytes() == (source / 'demo.js').read_bytes(), 'review script bytes preserved')
    (source / 'demo.js').unlink()
    check(run(source, directory / 'missing-script').returncode == 74, 'missing review script is I/O error')
    (source / 'demo.js').write_text("xluigen.registerAction('form.apply', () => true);\n")
    review = source / 'review.css'
    review.write_text(review.read_text().replace('url(', 'URL('))
    check(run(source, output).returncode == 0 and (output / 'minimal-preview.assets/review/RobotoFlex.ttf').is_file(), 'review URL function is case insensitive')
    previous = files(output)
    review.unlink()
    check(run(source, output).returncode == 74, 'missing review stylesheet is I/O error')
    check(files(output) == previous, 'failed review export preserves published preview')
print(f'{checks} checks, 0 failures')
