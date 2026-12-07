#pragma once

#include <Windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <string>
#include <vector>

// LiquidStart: data model + layout shared by the renderer and the input code.
// All layout numbers are in DIPs, relative to the glass slab's top-left corner.
namespace lstart
{

struct R
{
    float x = 0, y = 0, w = 0, h = 0;
    bool Hit(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    R Inset(float d) const { return { x + d, y + d, w - 2 * d, h - 2 * d }; }
};

constexpr float kPanelW = 840.0f;
constexpr float kPanelH = 572.0f;
constexpr float kPad    = 44.0f;  // transparent margin around the slab, holds the soft shadow
constexpr float kRadius = 34.0f;
constexpr float kWinW   = kPanelW + 2 * kPad;
constexpr float kWinH   = kPanelH + 2 * kPad;
// Extra transparent strip below the slab: lets the glass droplet start at the taskbar Start button
constexpr float kExtra = 84.0f;

enum class Page { Pinned, AllApps, Search };

enum class K { None, Nav, SideTool, Tile, Row, RoundBtn, EditBtn, TileRemove, TileMove, SideRemove, RowPin, RowSide, AddPinnedSlot, AddSideSlot, BrowseBtn, Avatar, PowerItem, BarBtn, Cta, BatteryCard, SysCard, QuickTile };

struct Hit
{
    K   k = K::None;
    int i = -1;
    bool operator==(const Hit& o) const { return k == o.k && i == o.i; }
    bool operator!=(const Hit& o) const { return !(*this == o); }
};

struct Pinned
{
    std::wstring name;
    std::wstring target;   // anything ShellExecute understands: exe, URI, path
    wchar_t      glyph = 0xE838;  // Segoe Fluent Icons code point
    int          tint = 0;        // 0 lavender, 1 mint, 2 neutral, 3 salmon
};

struct AppEntry
{
    std::wstring name;
    std::wstring parsing;  // AppsFolder parsing name (AUMID or path)
    Microsoft::WRL::ComPtr<IShellItem> item;
};

struct RecentItem
{
    std::wstring name;
    std::wstring path;
};

struct Row
{
    std::wstring title;
    std::wstring sub;
    int          appIndex = -1;  // index into Model::apps, or -1 for a recent file
    std::wstring path;           // launch target for recent files
};

struct Model
{
    std::wstring            user;
    std::vector<Pinned>     pinned;
    std::vector<Pinned>     sideTools;
    std::vector<Pinned>     bottomBar;
    std::vector<Pinned>     quickAccess;
    std::vector<AppEntry>   apps;
    std::vector<RecentItem> recent;
    std::vector<Row>        rows;  // what the list area currently shows
};

struct Ui
{
    Page         page = Page::Pinned;
    std::wstring query;
    int          scroll = 0;
    int          selected = 0;
    bool         customizeMode = false;
    bool         powerOpen = false;
    K            toastKind = K::None;
    int          toastRow = -1;
    ULONGLONG    toastUntil = 0;
    Hit          hover;
    Hit          down;
};

// ---- Layout -----------------------------------------------------------------
namespace L
{
constexpr float kMainX = 212.0f;

inline R Sidebar()      { return { 18, 76, 166, 420 }; }
inline R Logo()         { return { 20, 22, 34, 34 }; }
inline R NavRect(int i) { return { 408.0f + 104.0f * i, 25, 100, 30 }; }
inline R SideTool(int i){ return { 26, 92.0f + 48.0f * i, 150, 40 }; }
inline R RoundBtn(int i){ return { 29.0f + 49.0f * i, 512.0f, 44, 36 }; }

inline R Title()        { return { 64, 22, 330, 34 }; }
inline R EditBtn()      { return { 734, 23, 34, 34 }; }
inline R Avatar()       { return { 778, 20, 40, 40 }; }

inline R Breadcrumb()      { return { 216, 90, 270, 24 }; }
inline R BrowseBtn()       { return { 514, 86, 88, 28 }; }

inline R Tile(int i)       { return { 212.0f + 134.0f * (i % 3), 126.0f + 174.0f * (i / 3), 124, 160 }; }
inline R TileRemove(int i) { const R t = Tile(i); return { t.x + t.w - 28, t.y + 6, 22, 22 }; }
inline R TileMove(int i)   { const R t = Tile(i); return { t.x + 6, t.y + 6, 22, 22 }; }
inline R SideRemove(int i) { const R s = SideTool(i); return { s.x + s.w - 26, s.y + 9, 22, 22 }; }
inline R ListArea()        { return { 210, 126, 394, 352 }; }
inline R ListRow(int i)    { return { 210, 126.0f + 44.0f * i, 394, 42 }; }
inline R RowPin(int i)     { const R r = ListRow(i); return { r.x + r.w - 96, r.y + 7, 44, 28 }; }
inline R RowSide(int i)    { const R r = ListRow(i); return { r.x + r.w - 48, r.y + 7, 44, 28 }; }
constexpr int kListRows = 8;

inline R Trio()         { return { 198, 504, 282, 50 }; }
inline R BarBtn(int i)  { return { 204.0f + 92.0f * i, 509, 86, 40 }; }
inline R Cta()          { return { 492, 504, 124, 50 }; }

inline R RingCard()     { return { 628, 76, 194, 158 }; }
inline R SysCard()      { return { 628, 246, 194, 108 }; }
inline R QuickCard()    { return { 628, 366, 194, 188 }; }
inline R QuickTile(int i){ return { 638.0f + 89.0f * (i % 2), 408.0f + 66.0f * (i / 2), 85, 60 }; }
inline R PowerPopup()   { return { 18, kPanelH - 230.0f, 172, 156 }; }
inline R PowerItem(int i){ return { 26, kPanelH - 224.0f + 36.0f * i, 156, 34 }; }
} // namespace L

} // namespace lstart