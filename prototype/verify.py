"""Targeted UI acceptance. Run against a served prototype with Playwright and Edge."""
import os
import sys
from playwright.sync_api import sync_playwright

url = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:2913"
with sync_playwright() as playwright:
    browser = playwright.chromium.launch(channel=os.environ.get("BROWSER_CHANNEL", "msedge"))
    page = browser.new_page(viewport={"width": 1366, "height": 800})
    errors = []
    page.on("pageerror", lambda error: errors.append(str(error)))
    page.goto(url)
    page.wait_for_selector(".asset")
    assert page.title().endswith("MontaDuo")
    assert page.locator("[data-split]").count() == 4
    for key, selector, axis in [
        ("pool", "aside", "width"), ("monitors", ".deck", "width"),
        ("rail", ".ruler .trackName", "width"), ("top", "aside", "height"),
    ]:
        target = page.locator(selector).first
        before = target.bounding_box()[axis]
        bound = page.locator(f'[data-split="{key}"]').bounding_box()
        x, y = bound["x"] + bound["width"]/2, bound["y"] + bound["height"]/2
        page.mouse.move(x, y)
        page.mouse.down()
        page.mouse.move(x + (24 if axis == "width" else 0), y + (24 if axis == "height" else 0), steps=4)
        page.mouse.up()
        assert target.bounding_box()[axis] >= before + 20, key

    for key in ("v1", "a1"):
        lanes = page.locator("[data-lane]")
        heights = lambda: lanes.evaluate_all("rows => rows.map(row => row.offsetHeight)")
        old = heights()
        page.locator(f'[data-lane="{key}"]').hover()
        page.keyboard.down("Shift")
        page.mouse.wheel(0, -120)
        page.wait_for_function("(h) => [...document.querySelectorAll('[data-lane]')].some((r,i)=>r.offsetHeight>h[i])", arg=old)
        page.keyboard.up("Shift")
        assert sum(a != b for a,b in zip(old, heights())) == 1
    page.mouse.wheel(0, -120)
    page.wait_for_function("Number(document.querySelector('#zoom').value)>100")
    page.click("#minus")
    page.locator("#zoom").press("Home")
    page.fill("#search", "缓慢推向")
    assert page.locator(".asset strong").inner_text() == "雾湖初醒"
    page.click('[data-view="cards"]')
    page.fill("#search", "压抑")
    assert page.locator(".asset").count() == 0
    page.click('[data-tab="history"]')
    assert page.locator(".asset").count() == 2
    page.locator(".asset").first.click()
    page.click("#assetInfo")
    assert "压抑" in page.locator("#dialogBody").inner_text()
    page.keyboard.press("Escape")
    page.fill("#search", "")
    page.locator(".asset").first.drag_to(page.locator('[data-lane="v2"]'),target_position={"x":18,"y":12})
    assert page.locator('[data-lane="v2"] .clip').count() == 2
    page.fill("#prop-rot","30")
    page.locator("#prop-rot").press("Enter")
    page.click("#undo")
    assert page.locator("#prop-rot").input_value() == "0"
    page.reload()
    assert page.locator("#pool.cards").count() == 1
    assert page.locator('[data-lane="a1"]').bounding_box()["height"] == 47
    assert not errors, errors
    browser.close()
    print("PASS dividers, wheel, track heights, media views, search, intent, drag, transforms and restore")
