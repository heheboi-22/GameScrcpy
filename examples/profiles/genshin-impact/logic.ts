const otherMenuControls = [
    controls.bag,
    controls.map,
    controls.character,
    controls.quest,
];

const jumpRegion = { x: 0.87, y: 0.64, width: 0.1, height: 0.13 };
const dashRegion = { x: 0.87, y: 0.81, width: 0.1, height: 0.13 };
const attackRegion = { x: 0.77, y: 0.74, width: 0.11, height: 0.13 };
const closeRegion = { x: 0.82, y: 0.0, width: 0.18, height: 0.14 };
const findOptions = (region: Region) => ({
    region,
    match: "grey" as const,
    threshold: 0.65,
    timeoutMs: 1000,
});

let actionHudVisible = false;
let manualUnlock = false;
let missingSince = -1;
let resumeAt = 0;

function enterMouseMode(): void {
    if (window.focused() && !controls.view.locked) {
        controls.view.lock();
    }
}

function exitMouseMode(): void {
    if (controls.view.locked) {
        controls.view.unlock();
    }
}

controls.menu.onPress(async () => {
    manualUnlock = false;
    missingSince = -1;
    if (actionHudVisible || controls.view.locked) {
        resumeAt = time.now() + 300;
        actionHudVisible = false;
        exitMouseMode();
        await controls.menu.tap();
        return;
    }
    try {
        const closeBtn = await vision.find("res/ui_close_x.png", {
            region: closeRegion,
            match: "grey",
            threshold: 0.65,
            timeoutMs: 250,
        });
        if (closeBtn !== null) {
            log.info("Close X found -> tapping", closeBtn.x, closeBtn.y);
            await touch.tap(closeBtn.x, closeBtn.y);
            return;
        }
    } catch {
        // fall back to default menu tap
    }
    await controls.menu.tap();
});

for (const control of otherMenuControls) {
    control.onPress(() => {
        manualUnlock = false;
        missingSince = -1;
        if (actionHudVisible || controls.view.locked) {
            resumeAt = time.now() + 300;
            actionHudVisible = false;
            exitMouseMode();
        }
    }, { consume: false });
}

controls.view.onLock(() => {
    manualUnlock = false;
});

window.onFocus(() => {
    if (actionHudVisible && !manualUnlock) {
        enterMouseMode();
    }
});

const icons = [
    ["res/hud_dash.png", dashRegion],
    ["res/hud_jump.png", jumpRegion],
    ["res/hud_glide.png", jumpRegion],
    ["res/hud_surf_jump.png", jumpRegion],
    ["res/hud_surf_dash.png", dashRegion],
    ["res/hud_sprint_jump.png", jumpRegion],
    ["res/hud_sprint_dash.png", dashRegion],
    ["res/hud_bow.png", attackRegion],
] as const;
let lastIcon: typeof icons[number] = icons[0];

async function hasActionGlyph(x: number, y: number): Promise<boolean> {
    const patch = await vision.findColor("#FFFFFF", {
        region: { x: x - 0.038, y: y - 0.057, width: 0.076, height: 0.114 },
        tolerance: 0.28,
        timeoutMs: 1000,
    });
    return patch !== null &&
        Math.abs(patch.x - x) <= 0.016 && Math.abs(patch.y - y) <= 0.024 &&
        patch.width >= 0.017 && patch.width <= 0.071 &&
        patch.height >= 0.035 && patch.height <= 0.108 &&
        patch.score >= 0.16 && patch.score <= 0.78;
}

async function checkActionHud(): Promise<boolean> {
    const buttons = await Promise.all([
        hasActionGlyph(0.92, 0.713),
        hasActionGlyph(0.92, 0.885),
        hasActionGlyph(0.822, 0.805),
    ]);
    if (buttons.filter(Boolean).length >= 2) {
        return true;
    }
    if (await vision.find(lastIcon[0], findOptions(lastIcon[1]))) {
        return true;
    }
    const matches = await Promise.all(icons.filter(icon => icon !== lastIcon).map(
        async icon => await vision.find(icon[0], findOptions(icon[1])) ? icon : null
    ));
    for (const icon of matches) {
        if (icon !== null) {
            lastIcon = icon;
            return true;
        }
    }
    return false;
}

async function watchActionHud(): Promise<void> {
    while (true) {
        const started = time.now();
        if (started < resumeAt) {
            await sleep(Math.ceil(resumeAt - started));
            continue;
        }
        try {
            const visible = await checkActionHud();
            if (started < resumeAt) {
                continue;
            }
            if (visible) {
                missingSince = -1;
                if (!actionHudVisible) {
                    actionHudVisible = true;
                    manualUnlock = false;
                    log.info("Action HUD detected -> mouse mode ON");
                    enterMouseMode();
                }
            } else if (actionHudVisible) {
                if (missingSince < 0) {
                    missingSince = time.now();
                } else if (time.now() - missingSince >= 150) {
                    actionHudVisible = false;
                    manualUnlock = false;
                    log.info("Action HUD gone -> mouse mode OFF");
                    exitMouseMode();
                }
            }
        } catch {
            missingSince = -1;
        }
        await sleep(Math.max(1, Math.ceil(50 - (time.now() - started))));
    }
}

watchActionHud();
