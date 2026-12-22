# The DeniC language

Statements end at the end of the line (or with `;`). Comments start with `//`. Code outside functions runs from top to bottom; if there is an `fn main()`, it runs last.

## Types

| Type | Meaning |
|---|---|
| `num` | exact number: any whole number or fraction, no size limit |
| `real` | fast approximate decimal; use it for games, roots and trigonometry |
| `bool`, `text` | `true`/`false`, and `"text with {values} inside"` (write `\{` for a plain brace) |
| `vec2` | a 2D point: `vec2(3, 4)`, with `.x` and `.y` |
| `[num]`, `[[text]]`, ... | lists. `vec` is short for `[real]` |
| `mat` | matrix of reals: `mat([1, 2], [3, 4])` |

Number literals are exact, so `0.1` is one tenth. A `num` becomes `real` automatically when needed; the other way needs `round`, `floor`, `ceil` or `num`. Exact numbers print as fractions; use `real(x)` to see decimals.

## Variables

```
var a = 5             // can change
var b, c: real        // several, without a value yet
let d = 10            // can't change
a += 1                // also -= *= /=
```

Lists are copied when assigned, so changing one never affects another. Parameters can't be changed.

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

## Bonds

`bond left == right` keeps an equation true. It belongs in the same block as its variables.

When a variable changes, DeniC decides what to update like this:

1. If exactly one variable has no value yet, it is computed.
2. If only one variable is free to change, it changes.
3. Otherwise, a variable standing alone on the left side changes: with `bond V == I * R`, changing `I` updates `V`.
4. Otherwise, the program stops and asks you to say what stays the same: `V = 20 keeping R`.

Changes travel through chains of bonds. Contradictions and equations with no solution stop the program with a message.

Equations are solved by algebra where possible. If not, `real` variables use Newton's method and `num` variables work when the equation is linear. Equations can have several solutions: for `a^2 == b`, DeniC keeps the sign `a` already had (positive at first); Newton's method finds one near the current value.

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

Rewinding further than the beginning stops at the beginning.

## Divide

```
divide biggest(a: [num]) -> num {
    one x    => x
    two l, r => max(l, r)     // l and r are already solved
}
```

`none` handles an empty list and is optional. A case can also be a block: `two l, r => { ... return x }`. Lists of 512 or more items are split across CPU cores, so the cases can't print, read input, use `random`, or change shared variables.

## Built-in functions

- **Math**: `abs min max floor ceil round gcd lcm sqrt exp ln log10 sin cos tan asin acos atan atan2 sinh cosh tanh`, and the constants `pi`, `tau`, `e`
- **Calculus**: `integral(f, a, b)`, `root(f, guess)`
- **Vectors**: `dot norm unit dist`; vectors also support `+`, `-` and multiplying or dividing by a number
- **Matrices**: `transpose det inverse identity(n) solve(A, b)`, `m[row, column]`, `.rows`, `.cols`
- **Lists**: `sum sort merge(sorted, sorted) join(a, b) map(f, list) fill(count, value)`, `list.push(x)`, `list.pop()`, `.len`. Indexes start at 0
- **Conversion**: `num real text`
- **Other**: `print(...)`, `input("question")`, `random()`, `random(1, 6)`, `stop("message")`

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
- `key.down("left")`, `key.pressed("space")`, `mouse.pos()`, `mouse.down()`, `mouse.pressed()`

Colors are names (`"red"`, `"pink"`, ...) or codes like `"#ff8800"`.

## Not there yet

Structs, separate modules, sound, a debugger, and exact matrices.
