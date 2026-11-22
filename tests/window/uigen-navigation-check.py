#!/usr/bin/env python3
"""Drive generated navigation through native input and the shared browser scenarios."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

spec = importlib.util.spec_from_file_location('uigen_render', Path(__file__).with_name('uigen-render-check.py'))
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
Session = module.Session


def key(code, char=None, modifiers=0):
    event = dict(event='KeyPressed', keycode=code, modifiers=modifiers)
    if char is not None:
        event['keychar'] = char
    return [event, dict(event, event='KeyReleased')]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('binary', nargs='?', default=str(Path(__file__).parent / 'stappler-build-navigation/x86_64-unknown-linux-gnu/debug/cc/testapp'))
    parser.add_argument('--out', type=Path)
    parser.add_argument('--width', type=int, default=1024)
    parser.add_argument('--height', type=int, default=600)
    args = parser.parse_args()
    checks = 0
    clicks = []

    def check(value, name, detail=''):
        nonlocal checks
        checks += 1
        if not value:
            raise AssertionError(name + ': ' + str(detail))
        print('[ OK ] ' + name, flush=True)

    with tempfile.TemporaryDirectory(prefix='xl-uigen-navigation-') as temporary:
        directory = Path(temporary)
        address = directory / 'inspector.sock'
        env = dict(os.environ, XL_UIGEN_NAVIGATION_TEST='1', XL_HIDE_FPS='1', XENOLITH_INSPECTOR_ADDRESS='unix:' + str(address))
        with (directory / 'native.log').open('wb') as log:
            process = subprocess.Popen([args.binary, '--headless', '--width', str(args.width), '--height', str(args.height)], env=env, stdout=log, stderr=log)
            session = None
            try:
                deadline = time.monotonic() + 30
                while time.monotonic() < deadline:
                    if process.poll() is not None:
                        raise RuntimeError((directory / 'native.log').read_text()[-4000:])
                    try:
                        session = Session(address)
                        break
                    except OSError:
                        time.sleep(0.05)
                if session is None:
                    raise RuntimeError('Inspector startup deadline')
                s = session
                s.call('frame', count=4)

                def wait(step):
                    deadline = time.monotonic() + 30
                    while True:
                        state = s.invoke('uigen-nav.state')
                        if state['pages'] == step['pages'] and state['overlays'] == step['overlays']:
                            return state
                        if time.monotonic() >= deadline:
                            raise AssertionError(step['name'] + ': ' + str(state) + '; boxes=' + str(s.invoke('uigen-nav.elements')) + '; clicks=' + str(clicks) + '; trace=' + str(s.invoke('uigen-nav.trace')))
                        s.call('frame', count=2)
                        time.sleep(0.02)

                def click(ident):
                    s.call('frame', count=2)
                    deadline = time.monotonic() + 30
                    previous = None
                    while True:
                        box = s.invoke('uigen-nav.elements')[ident]
                        if box == previous and s.invoke('uigen-nav.state').get('fontsReady') and box['hitDrawn'] and abs(box['drawnX']-box['x']) <= 1 and abs(box['drawnY']-(args.height-box['y']-box['height'])) <= 1:
                            break
                        if time.monotonic() >= deadline:
                            raise AssertionError('Element geometry did not settle: '+ident+': '+str(box))
                        previous = box
                        s.call('frame', count=2)
                        time.sleep(0.02)
                    x, y = box['drawnX'] + box['width'] / 2, box['drawnY'] + box['height'] / 2
                    clicks.append(dict(id=ident,box=box))
                    s.call('input', events=[dict(event='Begin', x=x, y=y, button='MouseLeft'), dict(event='End', x=x, y=y, button='MouseLeft')], native=True)
                    s.call('frame', count=3)

                def wait_input():
                    deadline = time.monotonic() + 30
                    while True:
                        native = s.call('window', op='text-session')
                        field = s.invoke('uigen-nav.field')
                        if native.get('enabled') and native.get('focused') and field.get('focused') and native.get('request') == field.get('serial'):
                            return native
                        if time.monotonic() >= deadline:
                            raise AssertionError('Native text session did not settle: '+str(native)+'; '+str(field))
                        s.call('frame', count=2)
                        time.sleep(0.02)

                scenarios = json.loads((Path(__file__).parents[1] / 'uigen/navigation-scenarios.json').read_text())
                for step in scenarios:
                    if 'click' in step:
                        click(step['click'])
                    if 'edit' in step:
                        wait_input()
                        s.call('text', op='insert', text=step['edit'], replaceStart=0, replaceLength=len(s.invoke('uigen-nav.field')['text']))
                        deadline = time.monotonic() + 30
                        while s.invoke('uigen-nav.field').get('text') != step['edit'] and time.monotonic() < deadline:
                            s.call('frame', count=2)
                            time.sleep(0.02)
                        check(s.invoke('uigen-nav.field').get('text') == step['edit'], 'native edit echo accepted', s.invoke('uigen-nav.field'))
                    if 'operation' in step:
                        s.invoke('uigen-nav.request', operation=step['operation'], target=step.get('target', ''))
                        s.call('frame', count=3)
                    state = wait(step)
                    check(state['pages'] == step['pages'] and state['overlays'] == step['overlays'], step['name'], state)
                    if step.get('focus'):
                        deadline = time.monotonic() + 30
                        while not s.invoke('uigen-nav.field').get('focused') and time.monotonic() < deadline:
                            s.call('frame', count=2)
                            time.sleep(0.02)
                        check(s.invoke('uigen-nav.field').get('focused'), 'label focus uses native input', s.invoke('uigen-nav.field'))
                    if 'draft' in step:
                        check(s.invoke('uigen-nav.field').get('text') == step['draft'], 'draft unchanged', s.invoke('uigen-nav.field'))
                trace = s.invoke('uigen-nav.trace')
                check(any(e['operation'] == 'action' and e['target'] == 'form.apply' and e['handled'] for e in trace), 'named native handler runs')
                check('retained draft' not in json.dumps(trace), 'trace omits control values')
                if args.out:
                    args.out.mkdir(parents=True, exist_ok=True)
                    (args.out / 'native-navigation-trace.json').write_text(json.dumps(trace, indent=2) + '\n')
                    (args.out / f'native-navigation-trace-{args.width}x{args.height}.json').write_text(json.dumps(trace, indent=2) + '\n')
                def navigate(operation, target=''):
                    before = s.invoke('uigen-nav.state')
                    pages, overlays = before['pages'][:], before['overlays'][:]
                    if operation == 'push':
                        pages.append(target)
                        overlays.clear()
                    elif operation == 'home':
                        pages, overlays = ['home'], []
                    elif operation == 'open-overlay':
                        overlays.append(target)
                    elif operation in ['back', 'close-overlay']:
                        if overlays:
                            overlays.pop()
                        elif operation == 'back' and len(pages) > 1:
                            pages.pop()
                    s.invoke('uigen-nav.request', operation=operation, target=target)
                    return wait(dict(name=operation, pages=pages, overlays=overlays))

                baseline_children = s.invoke('uigen-nav.state')['children']
                navigate('push', 'form')
                click('name-label')
                native_session = wait_input()
                serial = s.invoke('uigen-nav.state')['serial']
                navigate('push', 'home')
                check(not s.invoke('uigen-nav.state')['inputEnabled'], 'hidden field releases text input')
                navigate('back')
                renewed_session = wait_input()
                restored = s.invoke('uigen-nav.state')
                check(s.invoke('uigen-nav.field')['focused'] and restored['serial'] > serial and renewed_session['generation'] > native_session['generation'], 'return acquires fresh native text session', restored)
                navigate('open-overlay', 'confirm')
                s.call('input', events=key('TAB'), native=True)
                s.call('frame', count=3)
                check(s.invoke('uigen-nav.state')['focused'] in ['dialog-back', 'dialog-close', 'scrim-close'], 'Tab stays in overlay scope')
                box = s.invoke('uigen-nav.elements')['dialog-back']
                s.call('input', events=[dict(event='Begin', x=box['drawnX']+box['width']/2, y=box['drawnY']+box['height']/2, button='MouseLeft')], native=True)
                deadline = time.monotonic() + 30
                while not s.invoke('uigen-nav.state')['activeEvents'] and time.monotonic() < deadline:
                    s.call('frame', count=2)
                    time.sleep(0.02)
                check(s.invoke('uigen-nav.state')['activeEvents'] > 0, 'overlay holds active pointer')
                navigate('close-overlay')
                check(s.invoke('uigen-nav.state')['activeEvents'] == 0, 'closing overlay cancels held pointer')
                s.call('input', events=[dict(event='End', x=box['drawnX']+box['width']/2, y=box['drawnY']+box['height']/2, button='MouseLeft')], native=True)
                check(s.invoke('uigen-nav.state')['pages'] == ['home', 'form'], 'cancelled release does not activate exposed page')
                navigate('home')
                navigate('open-overlay', 'confirm')
                click('open-form')
                wait(dict(name='modal scrim closes', pages=['home'], overlays=[]))
                check(s.invoke('uigen-nav.state')['pages'] == ['home'], 'modal captures underlying navigation target')
                navigate('close-overlay')
                navigate('open-overlay', 'surface')
                click('open-form')
                wait(dict(name='outside surface navigates', pages=['home', 'form'], overlays=[]))
                check(s.invoke('uigen-nav.state')['pages'] == ['home', 'form'], 'outside surface reaches underlying page')
                navigate('home')
                for _ in range(12):
                    navigate('open-overlay', 'confirm')
                    navigate('close-overlay')
                check(s.invoke('uigen-nav.state')['children'] == baseline_children, 'overlay cycles retain no extra scene children')
                navigate('push', 'controls')
                click('anonymous-check-label')
                deadline = time.monotonic() + 30
                while s.invoke('uigen-nav.state')['focused'] != 'check' and time.monotonic() < deadline:
                    s.call('frame', count=2)
                    time.sleep(0.02)
                check(s.invoke('uigen-nav.state')['focused'] == 'check' and s.invoke('uigen-nav.controls')['checked'], 'label without id focuses checkbox without toggling it', s.invoke('uigen-nav.state'))
                print(f'{checks} checks, 0 failures', flush=True)
                s.call('quit')
            except BaseException:
                if args.out:
                    (args.out/'failure-native.log').write_text((directory/'native.log').read_text())
                if args.out and session:
                    try:
                        import base64
                        shot=session.call('screenshot')['data'].removeprefix('BASE64:')
                        (args.out/'failure.png').write_bytes(base64.urlsafe_b64decode(shot+'='*(-len(shot)%4)))
                        (args.out/'failure-scene.json').write_text(json.dumps(session.call('scene'),indent=2))
                    except (OSError, RuntimeError):
                        pass
                print((directory / 'native.log').read_text()[-16000:], flush=True)
                raise
            finally:
                if session:
                    session.socket.close()
                if process.poll() is None:
                    process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
