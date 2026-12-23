# The DeniC language

Statements end at the end of the line (or with `;`). Comments start with `//`. Code outside functions runs from top to bottom; if there is an `fn main()`, it runs last.

## Types

| Type | Meaning |
|---|---|
| `num` | exact number: any whole number or fraction, no size limit |
| `real` | fast approximate decimal; use it for games, roots and trigonometry |
| `complex` | `3 + 4i`; `i` is the imaginary unit unless you use that name yourself |
| `bool`, `text` | `true`/`false`, and `"text with {values} inside"` (write `\{` for a plain brace) |
| `color` | `"red"`, `"#ff8800"` or `rgb(255, 136, 0)`; see [Pixel art](#pixel-art) |
| `art` | a picture made of pixels |
| `vec2` | a 2D point: `vec2(3, 4)`, with `.x` and `.y` |
| `[num]`, `[[text]]`, ... | lists. `vec` is short for `[real]` |
| `{text: num}`, ... | maps; keys are `text` or `num` |
| `mat` | matrix of reals: `mat([1, 2], [3, 4])` |

Number literals are exact, so `0.1` is one tenth. A `num` becomes `real` automatically when needed; the other way needs `round`, `floor`, `ceil` or `num`. Exact numbers print as fractions; use `real(x)` to see decimals.

## Variables

```
var a = 5             // can change
var b, c: real        // several, without a value yet
let d = 10            // can't change
a += 1                // also -= *= /=
```

Lists, maps and structs are copied when assigned, so changing one never affects another. Parameters can't be changed.

## Operators

`+ - * / % ^`, `== != < <= > >=`, `and or not`, and factorial `5!`. Comparisons chain: `0 < x < 10`. A number right before a name or bracket multiplies: `2x`, `3(a + 1)`. This binds tightly, so `1/2x` is `1/(2x)`.

## Control flow

```
if a > 1 { ... } else if a == 0 { ... } else { ... }
let size = if a > 9 then "big" else "small"
while a > 0 { a -= 1 }
for i in 1..10 { ... }      // includes 10
for i in 0..<10 { ... }     // stops before 10
for item in list { ... }
repeat { ... } until done
```

`break`, `continue` and `return` work as usual.

## Functions

```
f(x) = x^2 + 1                       // math function; f'(x), f''(x) are derivatives
area(w, h) = w * h
fn greet(name: text, times: num) -> text { return "{name} x{times}" }
extern "m" fn cbrt(x: real) -> real  // call a C library
```

Math functions accept any types that fit. Derivatives work for functions of one variable. `extern` also allows the C types `int` and `float`.

Any function can also be called like a method: `x.f(a)` means `f(x, a)`.

Short functions can be written in place, for the built-ins that take one: `x => x^2`, `(a, b) => a + b`. They can use the variables around them, except in `integral`, `root` and `plot`, where they only see top-level variables.

## Structs

```
struct Point { x: num, y: num }

var p = Point(1, 2)          // or Point(y: 2, x: 1); fields left out get a default value
p.x += 5
fn moved(p: Point, dx: num) -> Point { return Point(p.x + dx, p.y) }
print(p.moved(3))
```

## Enums and match

```
enum Shape { Dot, Circle(r: real), Rect(w: real, h: real) }

fn area(s: Shape) -> real {
    return match s {
        Dot        => 0
        Circle(r)  => pi * r^2
        Rect(w, h) => w * h
    }
}
```

`match` works as a value or as a statement (`Circle(r) => { ... }`), and also on numbers and text. An enum match must handle every variant or have an `else`. Use `_` for a field you don't need. Enums can contain themselves, so trees are easy; see `examples/algebra.denic`. A variable without a value starts as the first variant.

## Maps

```
var ages = {"Ana": 30}
var empty: {text: num} = {}
ages["Dan"] = 25
ages["Dan"]                 // stops if the key is missing
ages.get("Eva", 0)          // 0 if it is missing
ages.has("Ana")   ages.remove("Ana")   ages.keys()   ages.values()   ages.len
for name in ages { ... }    // in the order they were added
```

## Modules

`use "shapes.denic"` brings in another file, found relative to the current one. Each file is loaded once. All names are shared, and code outside functions runs at that point.

## Bonds

`bond left == right` keeps an equation true. It belongs in the same block as its variables, and it only notices the variables written in it, not those used inside functions it calls.

When a variable changes, DeniC decides what to update like this:

1. If exactly one variable has no value yet, it is computed.
2. If only one variable is free to change, it changes.
3. Otherwise, a variable standing alone on the left side changes: with `bond V == I * R`, changing `I` updates `V`.
4. Otherwise, bonds are taken together, and variables you set yourself stay as they are.
5. If there is still more than one answer, the program stops and asks you to say what stays the same: `V = 20 keeping R`.

Changes travel through chains of bonds. Contradictions and equations with no solution stop the program with a message.

Equations are solved by algebra where possible. If not, `real` variables use Newton's method and `num` variables work when the equation is linear. Equations can have several solutions: for `a^2 == b`, DeniC keeps the sign `a` already had (positive at first); Newton's method finds one near the current value.

### Together

Several bonds can decide variables that none of them decides alone:

```
var x, y: num
bond x + y == 10
bond x - y == 2
print(x, y)                 // 6 4
```

Linear systems of `num` are solved exactly. Others use Newton's method; `num` answers are then checked exactly, so declare the variables as `real` if the solution isn't a fraction. Variables the bonds don't decide have no value yet.

### Inside structs

```
struct Circle {
    r, area: real
    bond area == pi * r^2
}
var c = Circle(r: 2)        // area is worked out
c.area = 100                // r follows
```

These bonds, limits and wishes can only use the struct's own fields. Fields you leave out have no value until they can be worked out, and print as `?`. `c.V = 20 keeping R` works for fields too. A struct with bonds can have at most 30 fields.

### Limits

`bond 0 <= x <= 800` always holds. A change that would break it goes only as far as the limit allows, and this works through other bonds too: with `bond V == I * R` and `bond V <= 10`, setting `I = 100` stops at the `I` where `V` is 10. Limits use `<=` and `>=`, between numbers.

### Wishes

`wish x == target` moves `x` to the target when it can, and as close as limits allow. A wish only changes its own variable and what follows from it. Everything else comes first: bonds, limits, and setting `x` yourself, which lasts until something the wish is connected to changes. Earlier wishes matter more. For a variable without a value, a wish is a default.

## Time

`bond x' == speed` says how fast `x` changes. `flow` moves time forward:

```
var pos: real = 100
var vel: real = 0
bond pos' == vel
bond vel' == -9.8
flow 0.5                    // half a second later
```

`flow` moves every such variable it can see, all at once, and other bonds stay true along the way. It uses a Runge-Kutta method that picks its own step size. `flow -1` goes back by calculation; with `remember`, `rewind` goes back exactly. Variables that move are `real`, `vec2` or `complex`, and need a starting value. For acceleration, use two bonds as above.

## Why

`why x` prints where the value of `x` comes from:

```
f = 212, from f == c * 9/5 + 32 (line 2)
  c = 100, set on line 4
```

It also tells when a limit stopped a change, and for remembered variables what the value was before.

## Imagine

```
imagine {
    x = 50
    print(area)             // as if x were 50
}                           // and everything is as it was
```

All variables come back, including lists, memory and time. Printing, drawing, files and `random` can't be undone. `keep` inside the block makes its changes stay. `return`, `break` and `continue` work, and leave the imagined future behind.

With `else`, anything that would stop the program ends the imagined future instead:

```
imagine { area = -4; keep } else { print("impossible") }
```

`flow`, `why`, `wish`, `imagine` and `keep` are only special at the start of a statement, so they still work as names.

## Memory

```
remember var x = 1          // keeps every earlier value
remember 600 var p = 0      // keeps at least the last 600
x.before                    // the previous value
x.before(3)                 // three changes ago
x.changes                   // how many earlier values there are
x.history                   // all of them as a list, current value last
rewind x                    // undo one change, and what it did to bonded variables
rewind x, p by 5
```

Rewinding further than the beginning stops at the beginning. Everything bonded to the variable returns to that moment as well, even if it isn't remembered itself.

## Divide

```
divide biggest(a: [num]) -> num {
    one x    => x
    two l, r => max(l, r)     // l and r are already solved
}
```

`none` handles an empty list and is optional. A case can also be a block: `two l, r => { ... return x }`. Lists of 512 or more items are split across CPU cores, so the cases can't print, read input, use `random`, change shared variables, or use `imagine`, `flow`, art blocks (`art(8, 8)` is fine), or bonds other than those inside structs.

## Pixel art

A picture is written as a drawing. Every pixel is a dot, which is empty, or the name of a color:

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

show(heart)                             // in the terminal
heart.save("heart.png", 16)             // 16 times as large
```

Without spaces, every letter is a pixel. With spaces, colors can have longer names: `. rose rose .`. Without `8 by 7`, the size is that of the drawing; without `{ }`, the art is empty. `art(16, 16)` and `art(16, 16, "blue")` make art inside an expression.

`heart[x, y]` is the color of a pixel, counted from 0 at the top left, and `heart[x, y] = "white"` paints it. Pixels outside are empty, and painting there does nothing. `heart.width` and `heart.height` give the size. Like lists, art is copied when assigned.

### Colors

A color is one of `white black red pink blue green yellow orange purple gray none`, a code like `#f80`, `#ff8800` or `#ff880080` (the last two digits say how solid it is), or made by a function:

- `rgb(red, green, blue)`, each from 0 to 255, and `hue(degrees)`: 0 is red, 120 green, 240 blue
- `mix(a, b, 0.3)` is 30% of the way from `a` to `b`; `fade(c, 0.5)` is half as solid
- `c * 0.7` is darker, `c * 1.2` brighter; `a + b` and `a - b` work on each channel
- `c.r`, `c.g`, `c.b` and `c.a` are the channels, as `real`

Colors can be bonded like numbers, and bonds with `mix` can be solved for either color.

### Living pictures

**Colors.** An art follows the color variables it was drawn with, if they are in the same block. When `r` changes, so does every pixel that was painted with `r`. Painting with a variable, `heart[0, 0] = r`, keeps this link; painting with `"red"` or a calculated color doesn't.

**Mirrors.** `bond heart[x, y] == heart[7 - x, y]` links pixels of one art. `x` and `y` are names for the place of the pixel. The pixel you paint decides, and at first, painted pixels win over empty ones. Several mirrors work together. A mirror can use variables, so it can move, or be switched off: `heart[if mirrored then 7 - x else x, y]`.

**Other art.** The same works between two pictures, in both directions:

```
var water = art(8, 7)
bond water[x, y] == heart[x, 6 - y]                         // a reflection
var big = art(16, 14)
bond big[x, y] == heart[floor(x / 2), floor(y / 2)]         // twice as large
```

Paint `water` and `heart` changes too.

**Equations.** Any other color on the right side is worked out for each pixel. Such an art can't be painted itself:

```
var t: real = 0
bond t' == 1
var moon = art(16, 16)
bond moon[x, y] == if (x - 4t)^2 + (y - 8)^2 < 20 then "yellow" else none
```

The art on the left needs a size first, and belongs in the same block as the bond. As with other bonds, only the variables written in the bond are noticed.

### Animation

A list of art is saved as an animation:

```
var frames: [art] = []
for i in 1..30 { flow 1/15; frames.push(moon) }
frames.save("moon.gif", 8, 15)          // 8 times as large, 15 frames per second
```

With `remember art canvas 16 by 16`, `rewind canvas` takes back a stroke, and `canvas.history.save("drawing.gif", 8)` shows how it was drawn.

### Tools

- `a.flip_x()` left to right, `a.flip_y()` upside down, `a.turn()` a quarter clockwise
- `a.crop(x, y, width, height)`, `a.paste(b, x, y)` puts `b` on top, `a.pour(x, y, color)` fills an area
- `a.colors()` lists the colors, `show(a)` prints the picture in the terminal, `print(a)` prints the names
- `a.save("file.png", scale)`, `frames.save("file.gif", scale, frames_per_second)`; without a scale, one pixel stays one pixel. A GIF has at most 255 colors in a frame, and pixels are either solid or empty
- `a.code("name")` is the art as DeniC source, ready to be written to a file and loaded with `use`

These give a new art, so write `heart = heart.flip_x()` to change it. See `examples/heart.denic` and the editor in `examples/pixels.denic`.

## Built-in functions

- **Math**: `abs min max floor ceil round gcd lcm sqrt exp ln log10 sin cos tan asin acos atan atan2 sinh cosh tanh`, and the constants `pi`, `tau`, `e`
- **Complex**: `re im conj arg abs`; `sqrt exp ln sin cos tan` accept complex numbers too
- **Calculus**: `integral(f, a, b)`, `root(f, guess)`, `formula(f')` gives the derivative as text
- **Algebra**: `roots([1, 0, -4])` finds every root of x^2 - 4; `fft(list)`, `ifft(list)`
- **Plots**: `plot(f, g, from, to)` opens a window; add `"file.png"` to save a picture instead
- **Vectors**: `dot norm unit dist`; vectors also support `+`, `-` and multiplying or dividing by a number
- **Matrices**: `transpose det inverse identity(n) solve(A, b)`, `m[row, column]`, `.rows`, `.cols`
- **Lists**: `sum sort merge(sorted, sorted) join(a, b) map(f, list) fill(count, value)`, `slice(from, to) reverse find contains`, `list.push(x)`, `list.pop()`, `list.remove(index)`, `.len`. Indexes start at 0
- **With functions**: `list.map(x => ...)`, `filter`, `any`, `all`, `sort_by(x => ...)`, `reduce(start, (total, x) => ...)`
- **Colors and art**: `rgb hue mix fade show`, and `flip_x flip_y turn crop paste pour colors code save` on art; see [Pixel art](#pixel-art)
- **Text**: `split trim upper lower replace find contains starts ends slice reverse`, `list.join(", ")`, `text[0]`, `.len`. `upper` and `lower` only change A-Z
- **Files**: `read_file(path)`, `write_file(path, text)`, `append_file(path, text)`, `file_exists(path)`
- **Conversion**: `num real text`
- **Other**: `print(...)`, `input("question")`, `random()`, `random(1, 6)`, `stop("message")`, `args()` (words after the file name), `clock()` (seconds, for timing)

## Games

```
window.start(800, 600, "Title")
while window.open() {            // one round per frame
    draw.clear("black")
    draw.circle(mouse.pos(), 20, "red")
}
```

- `window.dt()` seconds since the last frame, `window.time()`, `window.close()`, `window.screenshot("file.png")`
- `draw.clear(color)`, `draw.circle(pos, radius, color)`, `draw.ring(pos, inner, outer, color)`, `draw.rect(pos, size, color)`, `draw.line(from, to, width, color)`, `draw.heart(pos, size, color)`, `draw.text(text, pos, size, color)`, `draw.text_width(text, size)`
- `draw.triangle(a, b, c, color)`, `draw.image(path, pos, scale)`, `draw.art(art, pos, scale)`
- `sound.tone(frequency, seconds)`, `sound.play("file.wav")`
- `key.down("left")`, `key.pressed("space")`, `key.released("space")`, `mouse.pos()`, `mouse.down()`, `mouse.pressed()`

Colors are names (`"red"`, `"pink"`, ...), codes like `"#ff8800"`, or [color values](#colors).

## Not there yet

Storing functions in variables, private names in modules, a debugger, and exact matrices.
