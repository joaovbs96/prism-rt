# YarnSpiral

A ball of self-striping yarn, about 9.5 cm across, seen into its centre.

![The yarn around the hole, filling the picture](wide.jpg)

![Close-up of the hole](closeup.jpg)

The scene is `../YarnSpiral.usda` and its geometry is in `YarnSpiral_fibres.usdc`. The cameras
`Wide` and `CloseUp` give the two pictures above. From the `scenes` folder:

```
PrismRT --scene YarnSpiral.usda --camera /World/Wide --output wide.png
PrismRT --scene YarnSpiral.usda --camera /World/CloseUp --output closeup.png
```

Five more look at the ball from other places:

- `Macro`: the plies, the fibres and the stray hairs
- `LowYellow`: low along the yellow strands
- `Portrait`: upright, 3:4, for example `--width 1080 --height 1440`
- `EdgeLight`: hairs lit at the edge of the strands
- `Side`: from the side, across the thickness of the ring

In a PrismRT package, use `prism_render.bat` or `./prism_render.sh` in place of `PrismRT`.

usdview adds two lights of its own, which make this scene about twice as bright. To see only the
scene's lights, turn off **Enable Default Dome Light** and **Enable Default Camera Light** in the
**Lights** menu. usdview also leaves out the scene's ACES view, so its picture stays brighter than
these two.

## How the ball was made

Yarn looks simple, but a ball of it is one very long thread that touches itself everywhere and
never passes through itself. It was built in five steps.

1. **Wind the thread.** A program winds it the way a ball winder does: loop after loop passes
   beside a hole, each turned a little further than the one before. This gives the centre line
   of the thread, a long list of points.
2. **Remove the crossings.** So far the loops run straight through each other. The line is laid
   down again in winding order, and wherever a stretch would cut into what is already there it
   is moved a little further out from the centre.
3. **Settle.** A yarn solver, a physics simulation of thin rods in contact, lets the thread come
   to rest. It takes the line, the thickness of the thread and how it stretches, bends and rubs
   against itself. It gives back the same line with the loops lying against each other the way
   real yarn does.
4. **Turn the line into wool.** Sharp bends are rounded off and strands that still touch too
   closely are moved apart. The line is then covered with short pieces of plied yarn, shorter
   where it turns: six twisted plies of fine curves with loose fibres around them. The about
   52,000 pieces are instances of only 22 distinct ones: ten 3.6 mm long, and six each of 2.4 and
   1.2 mm for the tighter turns. About 1,500 longer stray hairs stick out. Stretches that cannot
   be seen are left out.
5. **Render.** The fibres use the MaterialX hair shader. The colour of the dye changes along the
   thread and is worked out in the material, with pale flecks in single plies. Area lights, a
   soft dome light and depth of field finish the picture.

## Credits

The solver ran as a separate program; none of its code or files is included here.

- Solver: [YarnBall](https://github.com/jerry060599/YarnBall), Copyright (C) 2025 Jerry Hsu,
  GPLv3.
- Paper: Jerry Hsu, Tongtong Wang, Kui Wu, Cem Yuksel. "Stable Cosserat Rods". SIGGRAPH 2025
  Conference Papers. <https://doi.org/10.1145/3721238.3730618>,
  [project page](https://graphics.cs.utah.edu/research/projects/stable-cosserat-rods/).
- Fibre material: MaterialX `chiang_hair_bsdf`.

## Licence

The scene and its pictures: [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/),
copyright 2026 João Vítor Silva.
Created with AI assistance and reviewed and edited by the author.
