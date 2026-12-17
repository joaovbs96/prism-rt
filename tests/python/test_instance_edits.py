"""Instance edits through the Python package: a world-space ground beside
instanced cards (the ground's own scene in a revision, src/scene/commit.cpp).
Moves, several edits between commits, additions, removals and visibility,
also while a progressive session renders, end in the image of a scene built
fresh in the same state. CPU."""

from __future__ import annotations

import numpy as np
import prismrt as prism

from conftest import cpu_session

AOVS = ["color", "depth", "prim_id"]
CARDS = 25


def card_transform(i: int, dx: float = 0.0, dy: float = 0.0) -> np.ndarray:
    return prism.translate(-2.0 + (i % 5) + dx, -2.0 + (i // 5) + dy, 0.0)


def build(renderer, state: dict) -> tuple[prism.Scene, dict]:
    """A ground quad (one placement: world space), a card mesh placed as
    instances, a light, an environment and a camera; `state` maps card index
    to (dx, dy) or None (hidden), and "extra" adds one more card."""
    scene = renderer.create_scene()
    scene.add_material(diffuse=(0.6, 0.6, 0.6), name="grey")
    scene.add_material(diffuse=(0.1, 0.6, 0.2), name="green")
    ground = np.array([[-4, -4, -0.5], [4, -4, -0.5], [4, 4, -0.5], [-4, 4, -0.5]], np.float32)
    scene.add_mesh(ground, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="ground")
    scene.add_instance("ground", materials=["grey"], prim_id=1, name="ground_instance")
    card = np.array([[-0.3, -0.3, 0], [0.3, -0.3, 0], [0.3, 0.3, 0], [-0.3, 0.3, 0]], np.float32)
    scene.add_mesh(card, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), instanced=True,
                   name="card")
    handles = {}
    for i in range(CARDS):
        offset = state.get(i, (0.0, 0.0))
        handles[i] = scene.add_instance("card", card_transform(i, *(offset or (0.0, 0.0))), materials=["green"],
                                        prim_id=10 + i, visible=offset is not None)
    if state.get("extra"):
        handles["extra"] = scene.add_instance("card", prism.translate(2.6, 2.6, 0.2), materials=["grey"], prim_id=99)
    scene.add_environment(color=(0.2, 0.3, 0.4))
    scene.add_light("sphere", transform=prism.translate(1, 1, 4), intensity=20, name="key")
    scene.add_camera(camera_to_world=prism.translate(0, 0, 8), focal_length=20, near_clip=0.1, far_clip=100,
                     name="camera")
    return scene, handles


def apply(scene, handles, before: dict, after: dict) -> None:
    for i in range(CARDS):
        a, z = before.get(i, (0.0, 0.0)), after.get(i, (0.0, 0.0))
        if (a is None) != (z is None):
            scene.set_visible(handles[i], z is not None)
        if z is not None and a != z:
            scene.set_transform(handles[i], card_transform(i, *z))
    if before.get("extra") != after.get("extra"):
        if after.get("extra"):
            handles["extra"] = scene.add_instance("card", prism.translate(2.6, 2.6, 0.2), materials=["grey"],
                                                  prim_id=99)
        else:
            scene.remove(handles.pop("extra"))


def image(renderer, scene) -> dict:
    result = cpu_session(renderer, scene, width=40, height=30, samples=4, aovs=AOVS).render()
    return {name: np.array(result.aov(name)) for name in AOVS}


def assert_fresh(renderer, scene, state: dict, what: str) -> None:
    fresh, _ = build(renderer, state)
    fresh.commit()
    got, want = image(renderer, scene), image(renderer, fresh)
    for name in AOVS:
        assert np.array_equal(got[name], want[name]), f"{what}: {name} differs from a scene built fresh"


def test_moves_and_edits_match_a_fresh_scene(renderer):
    state: dict = {}
    scene, handles = build(renderer, state)
    first = scene.commit()
    assert first.placements_attached == CARDS + 1
    steps = [
        ("move one card", {3: (0.2, 0.1)}),
        ("move it again (the spare in place)", {3: (0.25, 0.1)}),
        ("several moves and a hidden card", {3: (0.3, 0.0), 7: (-0.2, 0.2), 12: None}),
        ("add a card, show the hidden one, move another", {12: (0.0, 0.0), 20: (0.1, -0.1), "extra": True}),
        ("remove the added card and move", {"extra": False, 20: (0.15, -0.1)}),
        ("hide every card", {i: None for i in range(CARDS)}),
        ("show them again", {i: (0.0, 0.0) for i in range(CARDS)}),
    ]
    for what, change in steps:
        after = dict(state)
        after.update(change)
        apply(scene, handles, state, after)
        state = after
        result = scene.commit()
        if what.startswith("move it again"):
            assert result.revision_reused, f"{what}: not updated in place"
        assert_fresh(renderer, scene, state, what)


def test_edits_while_a_progressive_session_renders(renderer):
    state: dict = {}
    scene, handles = build(renderer, state)
    scene.commit()
    session = cpu_session(renderer, scene, width=40, height=30, samples=1 << 20, aovs=AOVS)
    session.start()
    try:
        for step in range(12):
            after = dict(state)
            after[step % CARDS] = (0.05 * step, -0.03 * step)
            if step == 5:
                after[9] = None
            if step == 8:
                after["extra"] = True
            apply(scene, handles, state, after)
            state = after
            scene.commit()
    finally:
        session.cancel()
        session.wait()
    assert_fresh(renderer, scene, state, "after edits beside a progressive session")
