#!/usr/bin/env python3
"""Fruitcord: an unofficial Discord client for the GTA VI phone (FruitBasket app, see docs/apps.md), in FruitBasket's
look (phonekit.look). It signs in as a bot. Pages (app.c PG_*): 0 Servers, 1 Direct Messages and 2 Settings (the tab bar),
3 a server's channels, 4 a channel's messages, 5 the voice channel the bot is in, 6 its soundboard, 7 quick replies,
8 reactions, 9 people found in a server, 10 a person in the voice channel, 11 one message in full, 12 its picture, 13 About.
Pages 0-10 (LIST_PAGES) are the same screen: ROWS focusable rows under multi-line texts that app.c fills for the page on screen (the way apps/mvfg and
FruitBasket's own lists do it; not ui.list_view: FruitBasket 0.2.9's list rows went dead or stayed off for whole game
sessions).

Values (set by app.c):
  TEXT(0) what's open (the server, the channel): the nav bar's title on the channels, messages and voice pages
  TEXT(1) the status line (loading, errors, where the other rows are): pinned over the tab bar on the list pages (in the
          page it scrolls away: the list keeps the focused row in view), in the page on the message and picture pages
  the list pages: the texts of ROW_TEXTS hold the rows, ROWS_PER to a text, a row three lines (its title, a gray second
             line, a blank one: "~n~ ~n~" between rows)
  the message page: TEXT(2) who wrote it and when, TEXT(4)..(8) its text, in five pieces
  INT(0)  1 while the bot may write in the open channel (messages: Write a message shows; a message: Reply is gray otherwise)
  INT(1)  the list pages: the rows filled (1..ROWS; the rows past it are hidden)
  INT(2)  1 on the list pages (Left / Right on a row page the list)
  INT(4)  a message: 1 while it is the bot's own (Edit, Delete)   INT(5)  a message: 1 while it has a picture"""
import os, sys
sys.path.insert(0, os.path.join(os.environ.get('FRUITBASKET') or
                                os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'FruitBasket'), 'sdk', 'layout'))
from phonekit import App, look
from phonekit.look import pt
from phonekit.ui import *

W = 864; X = pt(15)
PT, LINE = 34, 46              # list text: a line of game text is 46 units at 34 pt (apps/fruitbasket's lists; 51 at 38)
ROW_H = 3 * LINE               # a row: title, second line, a blank line (texts drift off rows of any other height)
ROW_TEXTS = (2, 4, 5, 6, 7, 8, 9)   # (not 3: the game cuts that one short)
ROWS_PER = 3                   # rows to a text (a text is 511 bytes: app.c cuts a row to fit)
ROWS = len(ROW_TEXTS) * ROWS_PER    # app.c ROWS
PG_SERVERS, PG_DMS, PG_SETTINGS, PG_CHANNELS, PG_MESSAGES, PG_VOICE, PG_SOUNDS, PG_QUICK, PG_REACT, PG_MEMBERS, PG_PERSON, PG_MESSAGE, PG_PICTURE, PG_ABOUT = range(14)
LIST_PAGES = tuple(range(PG_SERVERS, PG_PERSON + 1))   # (a screen shared by pages: a run of them)
TITLES = {PG_SERVERS: 'Servers', PG_DMS: 'Direct Messages', PG_CHANNELS: 'Channels', PG_MESSAGES: 'Messages',
          PG_MESSAGE: 'Message', PG_SETTINGS: 'Settings', PG_VOICE: 'Voice', PG_SOUNDS: 'Soundboard', PG_QUICK: 'Quick reply',
          PG_REACT: 'React', PG_MEMBERS: 'People', PG_PERSON: 'In the channel', PG_PICTURE: 'Picture', PG_ABOUT: 'About'}
TABS = [('Servers', 'apps'), ('Messages', 'home'), ('Settings', 'sliders')]   # (pages 0, 1, 2: L1 / R1 go through the first pages)
# Circle: a message -> its channel -> the server's channels -> Servers (from a DM app.c goes on to Direct Messages)
PARENT = {PG_CHANNELS: PG_SERVERS, PG_MESSAGES: PG_CHANNELS, PG_MESSAGE: PG_MESSAGES, PG_ABOUT: UP, PG_VOICE: PG_CHANNELS,
          PG_SOUNDS: PG_VOICE, PG_QUICK: PG_MESSAGES, PG_REACT: PG_MESSAGE, PG_MEMBERS: PG_CHANNELS, PG_PERSON: PG_VOICE, PG_PICTURE: PG_MESSAGE}

VERSION = '1.1.1'
app = App(name='Fruitcord', slug='fruitcord', glyph='APP_ICON_TEXT_MESSENGER_SMALL', icon='icon.png', version=VERSION, author='rigid94',
          description='Unofficial Discord client: a bot of yours reads and writes from the phone',
          # (short lines: the game's text runs wider than the preview's)
          about=dict(by='by rigid94', links=[('GitHub', 'rigid94/Fruitcord', 'https://github.com/rigid94/Fruitcord')],
                     sections=[('Version', ['Fruitcord ' + VERSION]),
                               ('Good to know', ['Unofficial: not made by Discord', 'Signs in as a bot, never as you',
                                                 'The token stays in token.txt, in its folder', 'Who reads that file can use the bot']),
                               ('Credits', ['FruitBasket by hadobedo', 'Voice: libdave by Discord, Opus', 'BearSSL by Thomas Pornin', 'stb_image by Sean Barrett'])],
                     note='Made with FruitBasket SDK'),
          parents=PARENT, **look.app_args(tabs=len(TABS)))

BAR_H = pt(24)                 # the status line over the tab bar

def nav_items():
    """The nav bar: the page's title (under a server: what's open, TEXT(0)); About on the tabs, Back on the pages
    under them."""
    n = app.current_page
    if n in (PG_CHANNELS, PG_MESSAGES, PG_VOICE):
        out = [label('TXT_Title', TITLES[n], 'WIDGET_HEADER_TEXT', CENTER(W - 2 * pt(70)), color=look.INK, size=44, halign='CENTER',
                     binding=bind_text(TEXT(0)), ellipsis=True)]
    else: out = [label('TXT_Title', TITLES.get(n, app.name), 'WIDGET_HEADER_TEXT', CENTER(), color=look.INK, size=44)]
    if n < len(TABS): out.append(look.bar_button(app, 'About', 'About', page_link(PG_ABOUT, n), right=True))
    elif n in PARENT:
        out.append(look.bar_button(app, 'Back', 'Back', [focusable(), selectable(UP if PARENT[n] == UP else goto(PARENT[n]))], chevron=True))
    return out
def status_bar():
    """The list pages: the status line, pinned over the tab bar."""
    if app.current_page not in LIST_PAGES: return []
    k = [rect('RECT_StatusBg', color=look.BG, lp=FILL()), look.hair('RECT_StatusTop'),
         label('TXT_Status', ' ', 'WIDGET_SUBHEADER_TEXT', LP(W - 2 * X, ha='HALIGN_LEFT', va='VALIGN_CENTER', m=(X, 0, 0, 0)), color=look.GRAY, size=pt(13),
               binding=bind_text(TEXT(1)), ellipsis=True)]
    return [panel('PAN_Status', k, LP(h=BAR_H, va='VALIGN_BOTTOM', m=(0, 0, 0, look.TAB_H)))]
app.header_items = nav_items
app.bar_items, app.bar_height = status_bar, BAR_H
app.footer_items = lambda: look.tab_bar(app, TABS)

def line(name, text_i, size, color, m, style='WIDGET_SUBHEADER_TEXT', **kw):
    return label(name, ' ', style, LP(W - 2 * X, ha='HALIGN_LEFT', m=m), color=color, size=size, binding=bind_text(TEXT(text_i)), **kw)

def row(i):
    """Row i: gray while focused; Cross posts DC_ROW<i>, Left / Right DC_PAGE (the windows before / after). Row 0 is
    always there (the page's entry focus can't be an element that hides); the others while INT(1) > i."""
    k = [rect('RECT_Cell', color=look.CELL, lp=FILL()), rect('RECT_Hilite', color=look.HILITE, lp=FILL(), binding=focus_binding()),
         look.hair('RECT_Sep', LP(h=3, va='VALIGN_BOTTOM', m=(X, 0, 0, 0)))]
    links = [bool_link('BehaviorSet.Behaviors.adjust.Enabled', INT(2), 0, op='GREATER')]
    if i: links.append(bool_link('Visible', INT(1), i, op='GREATER'))
    return panel('BTN_Row_%d' % i, k, LP(W, ROW_H), [focusable(), selectable(event('DC_ROW%d' % i)), adjustable(event('DC_PAGE'))],
                 binding=S('BindingSet', S('LinkRequests', *links)))

def rows():
    """The rows, and over them their texts: each text in a slot of its own, as high as its ROWS_PER rows, so every
    text sits the same way on its rows (texts placed by a margin from the list's top sat lower the further down)."""
    for i in range(ROWS): event('DC_ROW%d' % i)   # (in a run, before DC_PAGE: app.c takes EV_DC_ROW0 + i)
    col = stack('STACK_Rows', [row(i) for i in range(ROWS)], LP(W, va='VALIGN_TOP'), padding=0, behaviors=[nav(None)])
    top = (ROW_H - 2 * LINE) // 2
    def slot(k, t):
        return panel('PAN_RowText%d' % k, [label('TXT_Rows%d' % k, ' ', 'WIDGET_SUBHEADER_TEXT', LP(W - 2 * X, ha='HALIGN_LEFT', va='VALIGN_TOP', m=(X, top, 0, 0)),
                                                 color=look.INK, size=PT, halign='LEFT', binding=bind_text(TEXT(t)), rich=True)], LP(W, ROWS_PER * ROW_H))
    texts = stack('STACK_RowTexts', [slot(k, t) for k, t in enumerate(ROW_TEXTS)], LP(W, va='VALIGN_TOP'), padding=0)
    return panel('PAN_List', [look.hair('RECT_Top'), col, texts], LP(W, ROW_H * ROWS, ha='HALIGN_CENTER'))

def write_cell():
    """Write a message and the two picture buttons, over a channel's messages (shown while INT(0) is 1). In a column of
    their own: a lone focusable between navigable groups is skipped."""
    def cell(name, text, ev, sep):
        k = [rect('RECT_Cell', color=look.CELL, lp=FILL()), rect('RECT_Hilite', color=look.HILITE, lp=FILL(), binding=focus_binding())]
        if sep: k.append(look.hair('RECT_Sep', LP(h=3, va='VALIGN_BOTTOM', m=(X, 0, 0, 0))))
        k.append(label('TXT_' + name, text, 'WIDGET_SUBHEADER_TEXT', LP(ha='HALIGN_LEFT', va='VALIGN_CENTER', m=(X, 0, 0, 0)), color=look.LINK, size=pt(17)))
        return panel('BTN_' + name, k, LP(W, pt(44)), [focusable(), selectable(event(ev))], binding=bind_if('Visible', INT(0), 1, op='GREATER_EQUAL'))
    return stack('STACK_Write', [cell('Write', 'Write a message', 'DC_WRITE', True), cell('Quick', 'Quick reply', 'DC_QUICK', True),
                                 cell('Photo', 'Send newest camera photo', 'DC_PHOTO', True),
                                 cell('Shot', 'Send newest screenshot', 'DC_SHOT', False)],
                 LP(), padding=0, behaviors=[nav(None)])

def list_page():
    """The list pages: Write a message, the rows (one copy: the same on all of them)."""
    return stack('STACK_List', [write_cell(), rows()], LP(), padding=0)

@app.screen
def servers(): return list_page()
@app.page(PG_DMS)
def dms(): return list_page()
@app.page(PG_SETTINGS)
def settings(): return list_page()
@app.page(PG_CHANNELS)
def channels(): return list_page()
@app.page(PG_MESSAGES)
def messages(): return list_page()
@app.page(PG_VOICE)
def voice(): return list_page()
@app.page(PG_SOUNDS)
def sounds(): return list_page()
@app.page(PG_QUICK)
def quick(): return list_page()
@app.page(PG_REACT)
def react(): return list_page()
@app.page(PG_MEMBERS)
def members(): return list_page()
@app.page(PG_PERSON)
def person(): return list_page()

def text_panel(name, texts):
    """A block of wrapped text, focusable in a navigable of its own so the page scrolls down to it."""
    k = [line('TXT_%s%d' % (name, i), i, pt(15), look.INK, (X, 0, 0, 0), wrap=True, rich=True) for i in texts]
    p = panel('PAN_' + name, [rect('RECT_Cell', color=look.BG, lp=FILL()), stack('STACK_%sText' % name, k, LP(), padding=0)], LP(), [focusable()])
    return stack('STACK_' + name, [p], LP(), padding=0, behaviors=[nav(None)])

@app.page(PG_MESSAGE)
def message():
    return stack('STACK_Message', [
        line('TXT_MsgTitle', 2, pt(17), look.INK, (X, pt(12), 0, pt(2)), style='WIDGET_HEADER_TEXT', wrap=True, rich=True),
        line('TXT_MsgStatus', 1, pt(13), look.GRAY, (X, 0, 0, pt(6)), ellipsis=True),
        look.group('MsgActions', [look.cell('ROW_Reply', 'Reply', text_color=look.LINK, ev='DC_REPLY', enabled=INT(0)),
                                  look.cell('ROW_MQuick', 'Quick reply', text_color=look.LINK, ev='DC_MQUICK', enabled=INT(0)),
                                  look.cell('ROW_React', 'React', text_color=look.LINK, ev='DC_REACT', sep=False)]),
        panel('PAN_MsgGap', [], LP(h=pt(10))),
        text_panel('BodyA', (4, 5)), text_panel('BodyB', (6, 7, 8)),
        panel('PAN_MsgGap2', [], LP(h=pt(10))),   # (what only some messages take comes after the text, so the text stays near the top)
        look.group('MsgMore', [look.cell('ROW_View', 'View picture', text_color=look.LINK, ev='DC_VIEW', enabled=INT(5)),
                               look.cell('ROW_Edit', 'Edit', text_color=look.LINK, ev='DC_EDIT', enabled=INT(4)),
                               look.cell('ROW_Delete', 'Delete', text_color=look.RED, ev='DC_DELETE', sep=False, enabled=INT(4))]),
    ], LP(), padding=0)

@app.page(PG_ABOUT)
def about(): return look.about(app)

@app.page(PG_PICTURE)
def picture_page():
    """A message's picture: app.c paints it into the slot VIEW (256 x 256, the picture whole in it)."""
    from PIL import Image
    tex = app.picture(Image.new('RGBA', (256, 256), (24, 26, 32, 255)), 256, slot='VIEW')
    side = W - 2 * X
    return stack('STACK_Picture', [
        line('TXT_PicStatus', 1, pt(13), look.GRAY, (X, pt(10), 0, pt(8)), ellipsis=True),
        image('IMG_View', tex, LP(side, side, ha='HALIGN_CENTER')),
    ], LP(), padding=0)

# Sample values for the PC preview (sdk/tools/render.py --state settings, with --int PhoneNav._widgetHeaderText=<page>)
def _row(a, b, c='GRAY_MID'): return '%s~n~~COLOR_%s~%s~s~' % (a, c, b)
PREVIEW_STATES = {'settings': {'texts': {
    TEXT(1): 'Live updates on',
    TEXT(2): '~n~ ~n~'.join([_row('Fruit Bot', 'The bot you are signed in as'), _row('Post as', 'The bot'), _row('Share camera photos', '#general', 'PHONE_OS_BLUE')]),
    TEXT(4): '~n~ ~n~'.join([_row('Check again', 'Connects again with the token in token.txt'), _row('Sign out', "Deletes the bot's token from this console")])},
    'ints': {INT(1): 5, INT(2): 1}}}

if __name__ == '__main__':
    app.main()
