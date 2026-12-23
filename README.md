# DeniC

A small compiled language for math, where equations stay alive. Named after Denisa.

```
var c, f: num
bond f == c * 9/5 + 32

c = 100
print(f)      // 212
f = 32
print(c)      // 0
```

- **Bonds**: write an equation once. When any variable changes, the others follow.
- **Together**: several bonds are solved as one system, exactly.
- **Living types**: a `struct` can carry its own bonds. Set a circle's area and its radius follows.
- **Limits and wishes**: `bond 0 <= x <= 800` always holds; `wish x == mouse_x` holds when it can.
- **Time**: `bond pos' == vel` describes motion, and `flow 0.1` lets time pass.
- **Why**: `why f` explains where a value came from.
- **Imagine**: `imagine { ... }` tries a future, then returns to the present.
- **Memory**: `remember var x` keeps its past. `rewind x` goes back, along with everything bonded to it.
- **Divide**: solve two halves and join them. Big lists use several CPU cores.
- **Living pixel art**: draw half a heart and the other half follows. Change the red, and its shadow changes too.
- **Exact math**: `1/3 + 1/6` is `1/2`, `2^200` is exact, and `f'(x)` is the real derivative.
- **Rich types**: structs, enums with `match`, maps, complex numbers, vectors and matrices.
- **Built-in tools**: lambdas, plotting, polynomial roots, FFT, text, files, modules.
- **Games**: draw, play sounds, read keys and the mouse, through raylib.

![Two Hearts, a game written in DeniC](docs/two_hearts.png)

*Two Hearts, a game written in DeniC. While one heart holds on, the other flies. The physics are six bonds, the dots are an imagined future, and turning back time is one `rewind`.*

## Pixel art

![A beating heart](docs/heart.gif)

```
var r, d: color
bond d == r * 0.7                       // the shadow is always a darker red
r = "#e63946"

art heart 8 by 7 {
    .rr.
    rrrr
    rrrr
    drrr
    .drr
    ..dr
    ...d
}
bond heart[x, y] == heart[7 - x, y]     // draw one half, the other follows
heart.save("heart.png", 16)
```

Pictures are made of bonds too. They can mirror each other, follow their colors, be drawn by equations, move with time, and be saved as PNG or GIF. None of this needs raylib.

![A pixel art editor written in DeniC](docs/pixels.png)

*[A pixel art editor in DeniC](examples/pixels.denic). The mirror, the shades and the water are bonds, and undo is one `rewind`.*

## Plots

![A plot made by DeniC](docs/plot.png)

*`plot(f, f', f'', 0, 15)`: a function with its first and second derivative.*

## Build

You need clang, make and LLVM 18 (`llvm-dev`). Games also need raylib. Tested on x86-64 Linux.

```
make
make test
build/denic run examples/tour.denic
build/denic run examples/alive.denic          # living bonds, time, why and imagine
build/denic run examples/algebra.denic        # a small algebra system written in DeniC
build/denic run examples/plot.denic           # a function and its derivatives
build/denic run examples/heart.denic          # a beating heart, as PNG and GIF
build/denic run examples/pixels.denic         # the pixel art editor
build/denic run examples/two_hearts.denic     # the game
build/denic build program.denic -o program    # a standalone executable
```

The full language is described in [docs/LANGUAGE.md](docs/LANGUAGE.md).

For colors in Visual Studio Code, see [editor/vscode](editor/vscode/README.md).

## How it works

| File | Job |
|---|---|
| `src/lexer.c`, `src/parser.c` | text to syntax tree |
| `src/symbolic.c` | derivatives, and solving equations for each variable |
| `src/codegen.c` | type checking and LLVM IR |
| `src/main.c` | the `denic` command |
| `runtime/num.c` | exact fractions and big numbers |
| `runtime/bond.c` | bonds, limits, wishes, time, memory, why and imagine |
| `runtime/data.c` | structs, maps, complex numbers, text and files |
| `runtime/art.c`, `runtime/image.c` | colors, pixel art, PNG and GIF files |
| `runtime/rt.c` | garbage collector, lists, matrices, calculus, threads |
| `runtime/game.c` | drawing, sound and plots, on raylib |

## License

[MIT](LICENSE)
