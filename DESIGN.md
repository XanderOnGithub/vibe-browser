# Veylune design guide

Veylune gives the page most of the window. The browser’s identity comes through in the indigo focus ring, softly rounded controls, and the crescent app mark. Use native Windows controls for typing, keyboard focus, menus, and window management.

## Color and contrast

| Role | Light | Dark |
| --- | --- | --- |
| Tab strip | `#EDF1F7` | `#191C22` |
| Toolbar | `#F6F8FC` | `#1E2127` |
| Text field | `#FFFFFF` | `#282C35` |
| Primary chrome text | `#202020` | `#F2F2F2` |
| Quick Search secondary text | `#4B596E` | `#B2BECF` |
| Selected search row | `#EAEBF9` | `#3B3F5C` |
| Address focus ring | `#6269AE` | `#A7A8F1` |

Keep text surfaces opaque in light mode. In dark mode, Windows acrylic can appear around the search field and results with a solid fallback. The light text field has a 16.3:1 text contrast ratio. Aim for WCAG AA contrast for text colors and visible focus for every interactive control. Use the user’s Windows system colors in high contrast. Write connection warnings in words so the status remains clear without color.

## Layout and icons

- Place tabs in the title bar alongside the Windows caption buttons. Keep a clear drag area and one navigation row below. The address field is centered when space allows and caps at 640 DIP. On narrow windows, preserve the navigation buttons and let the address field use the available space between them.
- Give Back, Forward, Reload, and the menu 42-by-40 DIP hit areas. Use 17 DIP Segoe Fluent Icons for toolbar actions, 15 DIP icons for denser rows and New Tab, and 13 DIP icons for window controls. Use a 10 DIP tab close glyph within its 26 DIP hit target. Use a quiet filled surface behind New Tab and the menu to make those actions easier to spot. Use Segoe MDL2 Assets when Fluent Icons is unavailable. Give icon buttons native accessible names. In the overflow menu, align action icons at left and keyboard shortcuts at right. Keep disabled actions visible at reduced emphasis.
- Use approximately 6 DIP corner radii for tabs and button states and 12 DIP for the address field. Reserve indigo for focus, selection, and interaction feedback.

## Motion and response

- Open Quick Search with immediate input focus. Use a 6 DIP, 100 ms ease-out entrance when Windows animation settings allow it. Keep item highlighting immediate.
- Keep address and Quick Search suggestions local while typing. Defer network activity until the user submits a result.
- Use Segoe UI and per-monitor DPI scaling. Preserve native text selection, IME behavior, and keyboard focus. Add UI text when it guides an action or explains a state.
