# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# The Intent wire contract in src/intent/contract matches the dictionary export its export.json names. Public builds
# only check the header against export.json; this compares both with the internal dictionary repository.

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

pytestmark = pytest.mark.infra  # reads the internal dictionary repository: runs in LibCI (--live), not in GitHub

CONTRACT = Path( __file__ ).resolve().parents[2] / 'src' / 'intent' / 'contract'


def git( *args ):  # never prompts: an agent without access to the repository fails at once
    return subprocess.run( [ 'git', '-c', 'credential.interactive=never', *args ], capture_output=True, text=True,
                           env=dict( os.environ, GIT_TERMINAL_PROMPT='0' ) )


def test_contract_matches_dictionary( tmp_path ):
    manifest = json.loads( ( CONTRACT / 'export.json' ).read_text( encoding='utf-8' ) )
    repo = tmp_path / 'dictionary'
    git( 'init', '--quiet', str( repo ) )
    fetched = git( '-C', str( repo ), 'fetch', '--quiet', '--depth', '1', manifest['upstream_repository'],
                   manifest['upstream_commit'] )
    if fetched.returncode:
        pytest.skip( f"no access to {manifest['upstream_repository']}: {fetched.stderr.strip()}" )
    git( '-C', str( repo ), 'checkout', '--quiet', 'FETCH_HEAD' )
    # --check rejects files it did not export, such as our .gitattributes
    contract = tmp_path / 'contract'
    contract.mkdir()
    for name in [ 'export.json', *manifest['files'] ]:
        shutil.copy( CONTRACT / name, contract )
    tool = repo / manifest['upstream_directory'] / 'tools' / 'export_intent_contract_bundle.py'
    subprocess.run( [ sys.executable, str( tool ), '--check', str( contract ) ], check=True )
