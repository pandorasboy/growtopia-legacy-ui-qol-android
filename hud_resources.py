"""Build the classic HUD Rml resource substitutions."""
from pathlib import Path

HERE = Path(__file__).resolve().parent
UI = 'assets/GameData/UI/'
CONSOLE = UI + 'Windows/Console/Console'
WORLD = UI + 'WorldUI/WorldUI'


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f'Unexpected 5.62 UI resource near {old[:75]!r}')
    return source.replace(old, new, 1)


def replace_section(source, start, end, replacement):
    begin = source.index(start)
    finish = source.index(end, begin)
    return source[:begin] + replacement + source[finish:]


def console_markup(source):
    source = replace_once(source, '<div class="input-panel">',
                          '<div class="input-panel" id="classic_composer_panel">')
    source = replace_once(source, '<div id="input-content"  style="width:100%;">',
                          '<div id="input-content">')
    return replace_once(
        source, """<div id="input-info" data-rml="len(ConsoleModel.InputText)+'/120'"/>""",
        """<div id="input-info"><span data-rml="len(ConsoleModel.InputText)+'/120'">0/120</span></div>""")


def world_markup(source):
    panel = """<div id="classic_gems_anchor" data-model="PlayerInfoModel">
            <div id="classic_gems" class="classic-gems" onclick="OnEvent(event, 'on-shop')">
                <div id="classic_gems_count">{{PlayerInfo.gemsCount}}</div>
                <div id="classic_gems_exact"></div>
                <div id="classic_gem_icon"></div>
            </div>
        </div>
        """
    # Preserve the native HUD so its buttons keep their stock event bindings.
    source = replace_once(source, 'class="world_ui full-hide"', 'class="world_ui full-hide classic-hide-stock"')
    source = replace_once(
        source, '{{PlayerInfo.gemsCount}}',
        '<span id="classic_stock_gems_count">{{PlayerInfo.gemsCount}}</span>'
        '<span id="classic_stock_gems_exact"></span>')
    stock_name = ('<TruncatingString id="player_name" lines="1" break-word="true" '
                  'data-attr-source="ToRMLText(PlayerInfo.name)"/>')
    source = replace_once(source, stock_name, stock_name + '<span id="classic_screenshot_name"></span>')
    return replace_once(
        source, '<div id="right_panel">',
        '<div id="classic_world_marker" style="display:none;"></div>\n        '
        '<div id="classic_frame_time"></div>\n        ' + panel + '<div id="right_panel">')


def resource_edits(apk):
    return {
        CONSOLE + '.rml': console_markup(apk.read(CONSOLE + '.rml').decode()).encode(),
        CONSOLE + '.rcss': apk.read(CONSOLE + '.rcss') + b'\n' + (HERE / 'classic-console.rcss').read_bytes(),
        WORLD + '.rml': world_markup(apk.read(WORLD + '.rml').decode()).encode(),
        WORLD + '.rcss': apk.read(WORLD + '.rcss') + b'\n' + (HERE / 'classic-world.rcss').read_bytes(),
    }
