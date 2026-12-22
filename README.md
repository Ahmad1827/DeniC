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
- **Memory**: `remember var x` keeps its past. `rewind x` goes back, along with everything bonded to it.
- **Divide**: solve two halves and join them. Big lists use several CPU cores.
- **Exact math**: `1/3 + 1/6` is `1/2`, `2^200` is exact, and `f'(x)` is the real derivative.
- **Games**: draw, read keys and play, through raylib.

![Two Hearts, a game written in DeniC](docs/two_hearts.png)

*Two Hearts, a small game written in DeniC. The hearts mirror each other through a bond.*

## Build

You need clang, make and LLVM 18 (`llvm-dev`). Games also need raylib. Tested on x86-64 Linux.

```
make
make test
build/denic run examples/tour.denic
build/denic run examples/two_hearts.denic     # the game
build/denic build program.denic -o program    # a standalone executable
```

The full language is described in [docs/LANGUAGE.md](docs/LANGUAGE.md).

## How it works

| File | Job |
|---|---|
| `src/lexer.c`, `src/parser.c` | text to syntax tree |
| `src/symbolic.c` | derivatives, and solving equations for each variable |
| `src/codegen.c` | type checking and LLVM IR |
| `src/main.c` | the `denic` command |
| `runtime/num.c` | exact fractions and big numbers |
| `runtime/bond.c` | bonds and memory |
| `runtime/rt.c` | garbage collector, lists, matrices, calculus, threads |
| `runtime/game.c` | raylib layer |

## License

[MIT](LICENSE)
