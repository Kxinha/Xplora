#!/usr/bin/env python3
"""Draws Xplora's own colourful Windows 11 style icon set (original artwork, no
Microsoft assets). Writes one SVG per freedesktop icon name into data/wicons.
Run: python3 -I tools/gen-win-icons.py"""
import os, sys

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "wicons")
HEAD = '<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32" viewBox="0 0 32 32">'
STROKE = "#8a96a3"

def svg(body, defs=""):
    return HEAD + (f"<defs>{defs}</defs>" if defs else "") + body + "</svg>\n"

def lg(id_, c1, c2, x2=0, y2=1):
    return (f'<linearGradient id="{id_}" x1="0" y1="0" x2="{x2}" y2="{y2}">'
            f'<stop offset="0" stop-color="{c1}"/><stop offset="1" stop-color="{c2}"/></linearGradient>')

# ---------------------------------------------------------------- folders
FOLDER_DEFS = lg("ff", "#ffd969", "#f7b52c")
def folder(glyph="", zipper=False):
    back = ('<path d="M3 8.5A2.5 2.5 0 0 1 5.5 6h6.4c.66 0 1.3.26 1.77.73L15.5 8.5h11A2.5 2.5 0 0 1 29 11v14.5'
            'a2.5 2.5 0 0 1-2.5 2.5h-21A2.5 2.5 0 0 1 3 25.5z" fill="#e0a21f"/>')
    front = ('<path d="M3 13.5A2.5 2.5 0 0 1 5.5 11h21a2.5 2.5 0 0 1 2.5 2.5v12a2.5 2.5 0 0 1-2.5 2.5h-21'
             'A2.5 2.5 0 0 1 3 25.5z" fill="url(#ff)"/>'
             '<path d="M5.5 11h21a2.5 2.5 0 0 1 2.4 1.8H3.1A2.5 2.5 0 0 1 5.5 11z" fill="#ffe7a3"/>')
    z = ""
    if zipper:
        z = '<rect x="14.5" y="11" width="3" height="17" fill="#5b6672"/>'
        for i in range(6):
            y = 11.6 + i * 2.6
            z += f'<rect x="{15 if i % 2 else 16}" y="{y:.1f}" width="1" height="1.6" fill="#e8edf2"/>'
        z += '<rect x="13.8" y="20" width="4.4" height="5" rx="1" fill="#3d4650"/><rect x="15.2" y="21.2" width="1.6" height="2.4" rx=".5" fill="#c9d1d9"/>'
    return svg(back + front + z + glyph, FOLDER_DEFS)

G_DOC = ('<path d="M12.5 15h5l2.5 2.5v6.5a1 1 0 0 1-1 1h-6.5a1 1 0 0 1-1-1v-8a1 1 0 0 1 1-1z" fill="#fff" stroke="#2f6fd6" stroke-width=".9"/>'
         '<path d="M13.5 19h4.5M13.5 21h4.5M13.5 23h3" stroke="#2f6fd6" stroke-width=".9"/>')
G_DOWN = ('<path d="M16 14.5v7" stroke="#14935a" stroke-width="2.2" stroke-linecap="round"/>'
          '<path d="M12.3 18.6 16 22.4l3.7-3.8" fill="none" stroke="#14935a" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round"/>'
          '<path d="M11.5 25h9" stroke="#14935a" stroke-width="2" stroke-linecap="round"/>')
G_PICS = ('<rect x="10.5" y="15" width="11" height="9.5" rx="1.4" fill="#3e8ede"/>'
          '<circle cx="18.6" cy="17.6" r="1.3" fill="#ffd43b"/>'
          '<path d="M10.5 22.5 14 18.8l3 3.2 1.6-1.6 2.9 2.6v.6a1.4 1.4 0 0 1-1.4 1.4h-8.2a1.4 1.4 0 0 1-1.4-1.4z" fill="#fff"/>')
G_MUSIC = ('<path d="M14.6 23.3V16l6-1.6v7.2" fill="none" stroke="#d6336c" stroke-width="1.7" stroke-linejoin="round"/>'
           '<ellipse cx="13.2" cy="23.4" rx="1.9" ry="1.5" fill="#d6336c"/><ellipse cx="19.2" cy="21.8" rx="1.9" ry="1.5" fill="#d6336c"/>')
G_VIDEO = ('<rect x="10.5" y="15" width="11" height="9.5" rx="1.6" fill="#7b4ae2"/>'
           '<path d="M14.6 17.4v4.7l3.9-2.35z" fill="#fff"/>')
G_PERSON = ('<circle cx="16" cy="17.2" r="2.4" fill="#2f6fd6"/>'
            '<path d="M11.4 25a4.6 4.6 0 0 1 9.2 0z" fill="#2f6fd6"/>')
G_PEOPLE = ('<circle cx="13.6" cy="17.6" r="2" fill="#2f6fd6"/><circle cx="18.6" cy="17.6" r="2" fill="#14935a"/>'
            '<path d="M9.8 25a3.8 3.8 0 0 1 7.6 0z" fill="#2f6fd6"/><path d="M14.8 25a3.8 3.8 0 0 1 7.6 0z" fill="#14935a"/>')
G_TEMPL = ('<rect x="11" y="15" width="10" height="10" rx="1.2" fill="#fff" stroke="#6b7785" stroke-width=".9" stroke-dasharray="1.6 1.2"/>'
           '<path d="M16 17.6v4.8M13.6 20h4.8" stroke="#2f6fd6" stroke-width="1.4" stroke-linecap="round"/>')
G_REMOTE = ('<circle cx="16" cy="19.8" r="4.6" fill="#2f6fd6"/>'
            '<path d="M11.4 19.8h9.2M16 15.2c-2.6 2.8-2.6 6.4 0 9.2M16 15.2c2.6 2.8 2.6 6.4 0 9.2" fill="none" stroke="#fff" stroke-width=".8"/>')

# ---------------------------------------------------------------- pages
PAGE = ('<path d="M9 3h10.2L26 9.8V27a2 2 0 0 1-2 2H9a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2z" fill="url(#pg)" stroke="%s" stroke-width="1"/>'
        '<path d="M19.2 3v4.8a2 2 0 0 0 2 2H26" fill="#e3e8ee" stroke="%s" stroke-width="1" stroke-linejoin="round"/>') % (STROKE, STROKE)
PAGE_DEFS = lg("pg", "#ffffff", "#f1f4f7")
def page(body=""):
    return svg(PAGE + body, PAGE_DEFS)
def badge(color, inner):
    return f'<rect x="3.5" y="15" width="13" height="12" rx="2" fill="{color}"/>' + inner

LINES = '<path d="M11 13.5h11M11 16.5h11M11 19.5h11M11 22.5h7" stroke="#9aa6b2" stroke-width="1.2" stroke-linecap="round"/>'
DOC_IN = '<path d="M6.5 18.5h7M6.5 21h7M6.5 23.5h4.5" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/>'
SHEET_IN = ('<rect x="6" y="17.5" width="8" height="7" fill="none" stroke="#fff" stroke-width="1"/>'
            '<path d="M6 21h8M10 17.5v7" stroke="#fff" stroke-width="1"/>')
SLIDE_IN = '<path d="M6.8 24.3v-2.5M9.9 24.3V19M13 24.3v-4" stroke="#fff" stroke-width="1.8" stroke-linecap="round"/>'
PDF_IN = ('<path d="M7 24.5c1.8-1.3 3.2-3.8 3.6-6.8.2-1.4-1.6-1.3-1.3.2.6 2.6 2.4 4.6 4.6 5.2 1.3.4 1.4-1.2.1-1.2-2.4 0-5 .9-7 2.6z" '
          'fill="none" stroke="#fff" stroke-width="1.1" stroke-linejoin="round"/>')
VIDEO_IN = '<path d="M8.3 18v6l5-3z" fill="#fff"/>'
AUDIO_IN = ('<path d="M9.4 24v-5.6l4-1.1v5.3" fill="none" stroke="#fff" stroke-width="1.3" stroke-linejoin="round"/>'
            '<circle cx="8.5" cy="24.1" r="1.3" fill="#fff"/><circle cx="12.5" cy="22.7" r="1.3" fill="#fff"/>')
SCRIPT_IN = '<path d="m6.3 18.4 2.6 2.4-2.6 2.4M10.3 24h3.6" fill="none" stroke="#fff" stroke-width="1.3" stroke-linecap="round" stroke-linejoin="round"/>'
WEB_IN = ('<circle cx="10" cy="21" r="4" fill="none" stroke="#fff" stroke-width="1"/>'
          '<path d="M6 21h8M10 17c-2.2 2.4-2.2 5.6 0 8M10 17c2.2 2.4 2.2 5.6 0 8" fill="none" stroke="#fff" stroke-width=".8"/>')
LIB_IN = ('<circle cx="10" cy="21" r="2.1" fill="none" stroke="#fff" stroke-width="1.3"/>'
          '<path d="M10 16.6v1.6M10 23.8v1.6M5.6 21h1.6M12.8 21h1.6M6.9 17.9l1.1 1.1M12 23l1.1 1.1M6.9 24.1 8 23M12 19l1.1-1.1" stroke="#fff" stroke-width="1.2" stroke-linecap="round"/>')
FONT_IN = '<path d="m6.4 25 3.6-9 3.6 9M7.7 22h4.6" fill="none" stroke="#fff" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/>'
BOOK_IN = '<path d="M6.5 17.5h5.5a1.5 1.5 0 0 1 1.5 1.5v6H8a1.5 1.5 0 0 1-1.5-1.5z" fill="none" stroke="#fff" stroke-width="1.2"/>'

# ---------------------------------------------------------------- devices and places
DISC = svg('<circle cx="16" cy="16" r="12.5" fill="url(#cd)" stroke="#8a96a3"/>'
           '<circle cx="16" cy="16" r="12.5" fill="url(#cd2)" opacity=".55"/>'
           '<circle cx="16" cy="16" r="4.2" fill="#eef2f6" stroke="#8a96a3"/><circle cx="16" cy="16" r="1.6" fill="#fff" stroke="#8a96a3" stroke-width=".7"/>',
           lg("cd", "#f4f6f8", "#c3ccd6", 1, 1) + '<linearGradient id="cd2" x1="0" y1="1" x2="1" y2="0"><stop offset=".15" stop-color="#7fd1ff" stop-opacity="0"/>'
           '<stop offset=".45" stop-color="#9b8cff"/><stop offset=".6" stop-color="#ff9bd2"/><stop offset=".85" stop-color="#ffe38a" stop-opacity="0"/></linearGradient>')

def drive(extra=""):
    return svg('<rect x="3" y="10.5" width="26" height="12" rx="2.5" fill="url(#dv)" stroke="#7d8996"/>'
               '<path d="M3.5 18.5h25v1.5a2.5 2.5 0 0 1-2.5 2.5H6A2.5 2.5 0 0 1 3.5 20z" fill="#a7b1bc"/>'
               '<circle cx="24.5" cy="20.4" r="1.1" fill="#2fbf71"/>' + extra, lg("dv", "#f7f9fb", "#cfd6de"))

USB = svg('<rect x="3" y="11" width="18" height="10" rx="2" fill="url(#ub)" stroke="#2f3a45"/>'
          '<rect x="21" y="12.5" width="8" height="7" rx=".8" fill="#d5dbe2" stroke="#7d8996"/>'
          '<rect x="23" y="14.3" width="1.6" height="1.4" fill="#5b6672"/><rect x="25.8" y="14.3" width="1.6" height="1.4" fill="#5b6672"/>'
          '<rect x="5.5" y="14.5" width="8" height="3" rx="1" fill="#2f6fd6"/>', lg("ub", "#5d6976", "#3a444f"))

MONITOR = svg('<rect x="2.5" y="4.5" width="27" height="18.5" rx="2" fill="#2b3440"/>'
              '<rect x="4" y="6" width="24" height="15.5" rx="1" fill="url(#sc)"/>'
              '<path d="M4 17c5-4.5 11-5.5 24-3v6.5a1 1 0 0 1-1 1H5a1 1 0 0 1-1-1z" fill="#ffffff" opacity=".16"/>'
              '<path d="M13 23h6l.8 3.2h-7.6z" fill="#8a96a3"/><rect x="9.5" y="26" width="13" height="2" rx="1" fill="#6b7785"/>',
              lg("sc", "#5fb2ff", "#1c5fc8", 1, 1))

DESKTOP = svg('<rect x="3" y="5" width="26" height="18" rx="2" fill="url(#dk)" stroke="#1f56b3"/>'
              '<path d="M3.5 17.5c6-4 13-5 25-2.5V21a1.5 1.5 0 0 1-1.5 1.5H5A1.5 1.5 0 0 1 3.5 21z" fill="#fff" opacity=".2"/>'
              '<rect x="3.5" y="20" width="25" height="2.5" fill="#173f86" opacity=".55"/>'
              '<path d="M13 23h6l.6 3h-7.2z" fill="#8a96a3"/><rect x="10" y="26" width="12" height="2" rx="1" fill="#6b7785"/>',
              lg("dk", "#6cc0ff", "#2a6fe0", 1, 1))

HOUSE = svg('<path d="M6 14.5 16 6l10 8.5V26a2 2 0 0 1-2 2H8a2 2 0 0 1-2-2z" fill="url(#hs)" stroke="#7d8996"/>'
            '<path d="M3.5 15.5 16 4.8l12.5 10.7" fill="none" stroke="#2f6fd6" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"/>'
            '<rect x="13" y="19" width="6" height="9" rx="1" fill="#f59f00"/>', lg("hs", "#ffffff", "#e7ecf1"))

def trash(full):
    papers = ('<path d="M10 9.5 9.2 3.8l5.4-.8.9 6.5z" fill="#fff" stroke="#8a96a3" stroke-width=".8"/>'
              '<path d="M15 9.5l1.6-6.2 5.2 1.3-1.3 4.9z" fill="#ffe08a" stroke="#c99a1e" stroke-width=".8"/>') if full else ""
    lid = '' if full else '<rect x="5.5" y="6.5" width="21" height="3" rx="1.2" fill="#c9d3de" stroke="#7d8996"/><path d="M13 6.5V5a1 1 0 0 1 1-1h4a1 1 0 0 1 1 1v1.5" fill="none" stroke="#7d8996"/>'
    body = ('<path d="M7.5 10h17l-1.6 16.4a2 2 0 0 1-2 1.8H11.1a2 2 0 0 1-2-1.8z" fill="url(#tb)" stroke="#7d8996"/>'
            '<path d="M12.2 13.5l.6 11.5M16 13.5V25M19.8 13.5l-.6 11.5" stroke="#9fb0c2" stroke-width="1.1" stroke-linecap="round"/>')
    return svg(papers + body + lid, lg("tb", "#eef4fa", "#c8d6e4"))

PHOTO = svg('<rect x="3.5" y="5.5" width="25" height="21" rx="2.5" fill="#fff" stroke="#8a96a3"/>'
            '<rect x="5.5" y="7.5" width="21" height="17" rx="1.2" fill="url(#sk)"/>'
            '<circle cx="21.5" cy="12" r="2.2" fill="#ffd43b"/>'
            '<path d="M5.5 21.5 12 14l5 6 2.6-2.6 6.9 6.6v.4a1.2 1.2 0 0 1-1.2 1.1H6.7a1.2 1.2 0 0 1-1.2-1.2z" fill="#2fb45a"/>'
            '<path d="M5.5 22.6 12 16.2l7.5 8.3H6.7a1.2 1.2 0 0 1-1.2-1.2z" fill="#1e8e3e"/>',
            lg("sk", "#9fd0ff", "#4a98e6"))

APP = svg('<rect x="3.5" y="5.5" width="25" height="21" rx="2.5" fill="#f7f9fb" stroke="#7d8996"/>'
          '<path d="M3.5 8A2.5 2.5 0 0 1 6 5.5h20A2.5 2.5 0 0 1 28.5 8v2.5h-25z" fill="#2f6fd6"/>'
          '<rect x="7" y="14" width="8" height="9" rx="1" fill="#cfe3fb"/><path d="M18 15h7M18 18h7M18 21h5" stroke="#9aa6b2" stroke-width="1.3" stroke-linecap="round"/>')

ICONS = {
    # folders
    "folder": folder(), "inode-directory": folder(),
    "folder-documents": folder(G_DOC), "folder-download": folder(G_DOWN),
    "folder-pictures": folder(G_PICS), "folder-music": folder(G_MUSIC), "folder-videos": folder(G_VIDEO),
    "user-home": folder(G_PERSON), "folder-publicshare": folder(G_PEOPLE), "folder-templates": folder(G_TEMPL),
    "folder-remote": folder(G_REMOTE), "network-workgroup": folder(G_REMOTE),
    "package-x-generic": folder(zipper=True),
    # places and devices
    "user-desktop": DESKTOP, "computer": MONITOR, "go-home": HOUSE,
    "drive-harddisk": drive(), "drive-harddisk-system": drive('<rect x="6" y="13" width="7" height="2.6" rx="1.3" fill="#2f6fd6"/>'),
    "drive-removable-media": USB, "drive-removable-media-usb": USB, "media-removable": USB,
    "media-optical": DISC, "drive-optical": DISC, "application-x-cd-image": DISC,
    "user-trash": trash(False), "user-trash-full": trash(True),
    # files
    "text-x-generic": page(LINES), "text-plain": page(LINES),
    "x-office-document": page(badge("#2b6cd9", DOC_IN)),
    "x-office-spreadsheet": page(badge("#1e8e3e", SHEET_IN)),
    "x-office-presentation": page(badge("#e8590c", SLIDE_IN)),
    "application-pdf": page(badge("#d93025", PDF_IN)),
    "image-x-generic": PHOTO,
    "video-x-generic": page(badge("#7b4ae2", VIDEO_IN)),
    "audio-x-generic": page(badge("#d6336c", AUDIO_IN)),
    "text-x-script": page(badge("#2b3440", SCRIPT_IN)),
    "text-html": page(badge("#2f6fd6", WEB_IN)),
    "application-x-sharedlib": page(badge("#5b6672", LIB_IN)),
    "font-x-generic": page(badge("#3d4650", FONT_IN)),
    "x-office-addressbook": page(badge("#0e8a8a", BOOK_IN)),
    "application-x-executable": APP, "application-x-desktop": APP,
    "application-x-generic": page(), "unknown": page(),
}

def main():
    os.makedirs(OUT, exist_ok=True)
    for f in os.listdir(OUT):
        if f.endswith(".svg"):
            os.remove(os.path.join(OUT, f))
    for name, data in ICONS.items():
        with open(os.path.join(OUT, name + ".svg"), "w") as fh:
            fh.write(data)
    print(len(ICONS), "icons written to", os.path.normpath(OUT))
    # resource list for the binary: the icons plus the Selawik font and its licence
    x = ['<?xml version="1.0" encoding="UTF-8"?>', '<gresources>', '  <gresource prefix="/io/github/kxinha/Xplora">']
    x += [f'    <file alias="wicons/{n}.svg" compressed="true">wicons/{n}.svg</file>' for n in sorted(ICONS)]
    x += [f'    <file alias="fonts/{f}">fonts/{f}</file>' for f in ("selawk.ttf", "selawksb.ttf", "selawkb.ttf", "OFL.txt")]
    x += ['  </gresource>', '</gresources>', '']
    with open(os.path.join(OUT, "..", "look.gresource.xml"), "w") as fh:
        fh.write("\n".join(x))

main()
