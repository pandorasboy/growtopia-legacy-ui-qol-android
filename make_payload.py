"""Generate the scoped UI resource replacements from the user's original APK."""
from pathlib import Path
import re
import sys
from zipfile import ZipFile

from hud_resources import resource_edits


def generate(apk_path, header):
    with ZipFile(apk_path) as apk:
        replacements = resource_edits(apk)
        flags = sorted(match[1] for name in apk.namelist()
                       if (match := re.fullmatch(r'assets/interface/flags/([a-z]{2})\.rttex', name)))
    with header.open('w', encoding='utf-8') as output:
        print('// Generated from the local HUD resource substitutions.', file=output)
        print('constexpr Asset kAssets[] = {', file=output)
        for path, content in replacements.items():
            path = path.removeprefix('assets/')
            decoded = content.decode()
            if ')CLASSIC_562"' in decoded:
                raise ValueError('Unexpected C++ raw string delimiter.')
            print(f'    {{"{path}", R"CLASSIC_562({decoded})CLASSIC_562"}},', file=output)
        print('};', file=output)
        print('constexpr std::string_view kLocalFlagCodes = "|' + '|'.join(flags) + '|";', file=output)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit('Usage: python3 make_payload.py base.apk payload.inc')
    generate(Path(sys.argv[1]), Path(sys.argv[2]))
