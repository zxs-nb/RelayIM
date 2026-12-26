"""Offline end-to-end tests. No provider calls, paid tokens or production database."""
import json, os, shutil, subprocess, sys, tempfile, unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
FAKE=r'''#!/usr/bin/env python3
import sys,os,json,re
from pathlib import Path
p=Path(sys.argv[0]).name
a=sys.argv[1:]
mode=os.environ.get("FIXTURE","good")
if '--help' in a or '--version' in a:
    print('test double --output-schema --output-last-message --sandbox --output-format --json-schema --output-junit --preset')
    sys.exit(0)
if p=='codex':
    prompt=sys.stdin.read()
    assert '--sandbox' in a and 'workspace-write' in a and 'M00' in prompt
    ver=Path('answer.cpp')
    n=int(ver.read_text())+1 if ver.exists() else 1
    if n>1 and mode=='good':
        assert 'fix lifetime' in prompt
    ver.write_text(str(n))
    for x in ('testing/M00.md','learning/M00.md','review/M00-handoff.md'):
        (Path('docs')/x).write_text('offline test data '*12)
    if mode=='rule':
        Path('AGENTS.md').write_text('modified')
    Path(a[a.index('--output-last-message')+1]).write_text(json.dumps({'verdict':'READY','summary':'implementation'}))
elif p=='agy':
    ticket,module,candidate=[s.split('=',1)[1] for s in Path('RELAY_REVIEW_INPUT.txt').read_text().splitlines()[:3]]
    if mode=='denied': print('tool denied',file=sys.stderr)
    if mode=='bad': print('PASS');sys.exit(0)
    if mode=='tamper': Path('answer.cpp').write_text('0')
    if mode=='stale': candidate='old'
    n=int(Path('answer.cpp').read_text())
    verdict='CHANGES' if n==1 or mode=='endless' else 'PASS'
    if mode=='blocked': verdict='BLOCKED'
    obj=dict(verdict=verdict,module=module,candidate=candidate,ticket=ticket,
        evidence='answer.cpp:33 test',counterexample='queue closed before callback',report='fix lifetime' if verdict=='CHANGES' else 'all clear')
    print(json.dumps({'status':'SUCCESS','structured_output':obj}))
elif p=='ctest':
    filename=a[a.index('--output-junit')+1]
    # Test environment intentionally has no FIXTURE, take test switch from temp binary directory.
    mode=(Path(sys.argv[0]).parent/'scenario').read_text()
    if mode=='failed' and Path('answer.cpp').read_text()=='1':sys.exit(1)
    if mode=='zero':xml='<testsuite/>'
    elif mode=='skip':xml='<testsuite><testcase><skipped/></testcase></testsuite>'
    else:xml='<testsuite><testcase name="probe" status="run"/></testsuite>'
    Path(filename).write_text(xml)
'''
class Automation(unittest.TestCase):
    def setUp(self):
        self.box=tempfile.TemporaryDirectory()
        self.addCleanup(self.box.cleanup)
        base=Path(self.box.name)
        self.bin=base/'bin'
        self.bin.mkdir()
        for name in ('codex','agy','cmake','ninja','ctest','notify-send'):
            path=self.bin/name
            path.write_text(FAKE)
            path.chmod(0o700)
        self.work=base/'repo'
        self.work.mkdir()
        for x in ('tracking','docs','tools','prompts','contracts'):
            shutil.copytree(ROOT/x,self.work/x,ignore=shutil.ignore_patterns('__pycache__'))
        shutil.copy(ROOT/'AGENTS.md',self.work)
        self.git('init','-q','-b','feat/test')
        self.git('add','.')
        self.git('-c','user.name=Test','-c','user.email=test@example.invalid','-c','commit.gpgsign=false','commit','-qm','baseline')

    def git(self,*args):
        subprocess.run(['git',*args],cwd=self.work,check=True)

    def call(self,action='run',mode='good',expected=0,note=''):
        (self.bin/'scenario').write_text(mode)
        args=[sys.executable,'tools/relay.py',action,'--local-tests']
        if note:args+=['--note',note]
        r=subprocess.run(args,cwd=self.work,env=dict(os.environ,PATH=str(self.bin)+':'+os.environ['PATH'],FIXTURE=mode),
                         text=True,capture_output=True,timeout=40)
        self.assertEqual(r.returncode,expected,r.stdout+r.stderr)
        state=self.work/'.git/relayim/state.json'
        return json.loads(state.read_text()) if state.exists() else {}

    def test_doctor_checks_flags(self):
        (self.bin/'agy').write_text('#!/bin/sh\necho unsupported\n')
        self.assertEqual(self.call('doctor',expected=2),{})

    def test_rework_then_wait(self):
        result=self.call()
        self.assertEqual((result['stage'],result['round']),('VERIFY',2))
        self.assertIn('|M01|WAIT|',(self.work/'tracking/status.md').read_text())
        self.assertEqual(self.call('accept',note='verified')['stage'],'DONE')
        self.assertIn('|M01|READY|',(self.work/'tracking/status.md').read_text())

    def test_controls(self):
        self.call()
        (self.work/'answer.cpp').write_text('7')
        self.call('accept',expected=2,note='attempt stale accept')
        self.assertEqual(self.call('rework',mode='manual',note='new changes')['stage'],'VERIFY')

    def test_bad_review(self):
        self.assertEqual(self.call(mode='bad',expected=2)['stage'],'BLOCKED')
        self.assertEqual(self.call('resume',mode='fixed')['stage'],'VERIFY')

    def test_wrong_candidate(self):
        self.assertEqual(self.call(mode='stale',expected=2)['stage'],'BLOCKED')
    def test_edited_copy(self):
        self.assertEqual(self.call(mode='tamper',expected=2)['stage'],'BLOCKED')
        self.assertEqual((self.work/'answer.cpp').read_text(),'1')
    def test_denial_exit_zero(self):
        self.assertEqual(self.call(mode='denied',expected=2)['stage'],'BLOCKED')
    def test_critical_untested(self):
        self.assertEqual(self.call(mode='blocked',expected=2)['stage'],'BLOCKED')
    def test_protected(self):
        self.assertEqual(self.call(mode='rule',expected=2)['stage'],'BLOCKED')
    def test_dirty(self):
        (self.work/'unfinished.txt').write_text('my work')
        self.assertEqual(self.call(expected=2),{})
    def test_budget(self):
        r=self.call(mode='endless',expected=2)
        self.assertEqual((r['stage'],r['round']),('BLOCKED',4))
    def test_zero_tests(self):
        self.assertEqual(self.call(mode='zero',expected=2)['stage'],'BLOCKED')
        self.assertFalse(list((self.work/'.git/relayim').rglob('agy.json')))
    def test_skipped(self):
        self.assertEqual(self.call(mode='skip',expected=2)['stage'],'BLOCKED')
    def test_failure_then_fixed(self):
        r=self.call(mode='failed')
        self.assertEqual((r['stage'],r['round']),('VERIFY',2))
if __name__=='__main__':unittest.main()
