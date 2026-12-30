# Zag examples

Every program here was compiled with `zag build` and run; the expected
output below is what the program printed. The sources live in
`skills/zag/examples/<name>/` and `skills/zag/validate.py` recompiles and
reruns them, comparing against `expected.txt`.

## Hello World

The smallest complete program. `print` on a `str` writes no newline.

```zag
fn main() -> i32 {
    print("Hello, World!");
    return 0;
}
```

Output:

```text
Hello, World!
```

## Variables and basic types

Immutable `let`, mutable `mut`, explicit annotations, an `i64` literal, and compound assignment.

```zag
fn main() -> i32 {
    let name: str = "Zag";
    let answer: i32 = 42;
    mut counter: i32 = 0;
    let ratio: f64 = 1.5;
    let big: i64 = 10000000000;
    let flag: bool = true;

    counter += 1;
    counter += 1;

    print(name);
    print(answer);
    print(counter);
    print(ratio);
    print(big);
    print(flag);
    return 0;
}
```

Output:

```text
Zag
42
2
1.5
10000000000
true
```

## Functions, parameters and recursion

Value parameters, a `mut` parameter (a mutable copy), and recursive `fib`.

```zag
fn add(a: i32, b: i32) -> i32 {
    return a + b;
}

fn fib(n: i32) -> i32 {
    if n < 2 {
        return n;
    }
    return fib(n - 1) + fib(n - 2);
}

fn bump(mut n: i32) -> i32 {
    n += 1;
    return n;
}

fn main() -> i32 {
    print(add(2, 3));
    print(fib(10));
    print(bump(41));
    return 0;
}
```

Output:

```text
5
55
42
```

## Conditionals

`if` / `else if` / `else` with early returns and short-circuit boolean operators.

```zag
fn classify(n: i32) -> i32 {
    if n > 100 {
        return 2;
    } else if n > 10 {
        return 1;
    } else {
        return 0;
    }
}

fn main() -> i32 {
    print(classify(500));
    print(classify(50));
    print(classify(5));

    let ready: bool = true;
    if ready && !(1 > 2) {
        print("ready");
    }
    return 0;
}
```

Output:

```text
2
1
0
ready
```

## Loops

`while`, `for i in a..b`, `continue`, `break`, and a range that runs zero times.

```zag
fn main() -> i32 {
    mut total: i32 = 0;
    while total < 10 {
        total += 3;
    }
    print(total);

    mut out: i32 = 0;
    for i in 0..5 {
        if i == 1 {
            continue;
        }
        if i == 4 {
            break;
        }
        out += i;
    }
    print(out);

    for i in 3..3 {
        print(i);
    }
    print("empty range done");
    return 0;
}
```

Output:

```text
12
5
empty range done
```

## Arrays

Fixed-size arrays, repeat literals, nested arrays, `len`, bounds-checked indexing.

```zag
fn main() -> i32 {
    let numbers: [i32; 5] = [10, 20, 30, 40, 50];
    let zeros: [i32; 3] = [0; 3];
    mut grid: [[i32; 2]; 2] = [[1, 2], [3, 4]];

    print(len(numbers));
    print(numbers[0]);
    print(zeros[2]);

    grid[1][0] = 9;
    print(grid[1][0]);

    mut sum: i32 = 0;
    for i in 0..5 {
        sum += numbers[i];
    }
    print(sum);
    return 0;
}
```

Output:

```text
5
10
0
9
150
```

## Structs

Struct definitions, literals, field access, pass-by-value, and copies on assignment.

```zag
struct Point {
    x: f64,
    y: f64
}

struct Player {
    name: str,
    health: i32
}

fn distance(p: Point) -> f64 {
    return p.x * p.x + p.y * p.y;
}

fn main() -> i32 {
    let a = Point { x: 3.0, y: 4.0 };
    print(distance(a));

    mut b = a;
    b.x = 0.0;
    print(a.x);
    print(b.x);

    let p = Player { name: "Ada", health: 100 };
    print(p.name);
    print(p.health);
    return 0;
}
```

Output:

```text
25
3
0
Ada
100
```

## Strings

Concatenation, comparison, byte length, and slicing; the concatenated string is freed.

```zag
import strings;

fn main() -> i32 {
    let greeting: str = "hello";
    let full: str = greeting + ", world";
    print(full);
    print(len(full));

    print(strings.eq(greeting, "hello"));
    print(strings.contains(full, "world"));

    let word: str = full[0..5];
    print(word);

    free(full);
    return 0;
}
```

Output:

```text
hello, world
12
true
true
hello
```

## A two-file project

`import util;` from `main.zag`, calling functions and building a struct from another file.

`main.zag`:

```zag
import util;

fn main() -> i32 {
    print(util.sum_to(10));
    print(util.twice("ab"));
    let p = util.Point { x: 2, y: 3 };
    print(util.manhattan(p));
    return 0;
}
```

`util.zag`:

```zag
struct Point {
    x: i32,
    y: i32
}

fn sum_to(n: i32) -> i32 {
    mut total: i32 = 0;
    for i in 1..n + 1 {
        total += i;
    }
    return total;
}

fn twice(s: str) -> str {
    return s + s;
}

fn manhattan(p: Point) -> i32 {
    mut x: i32 = p.x;
    mut y: i32 = p.y;
    if x < 0 {
        x = -x;
    }
    if y < 0 {
        y = -y;
    }
    return x + y;
}
```

Output:

```text
55
abab
5
```

## Heap allocation, `unsafe`, and `defer`

`alloc`/`free` with `defer`, pointer indexing inside `unsafe`, and in-place string append.

```zag
fn main() -> i32 {
    let buffer = alloc(u8, 8);
    defer free(buffer);

    unsafe {
        buffer[0] = 65;
        buffer[1] = 66;
        print(*buffer);
    }

    mut text: str = "a";
    text = text + "b";
    text = text + "c";
    print(text);
    free(text);
    return 0;
}
```

Output:

```text
65
abc
```

## FizzBuzz

Nested `if`/`else if` inside a `for` loop.

```zag
fn main() -> i32 {
    for i in 1..16 {
        if i % 15 == 0 {
            print("FizzBuzz");
        } else if i % 3 == 0 {
            print("Fizz");
        } else if i % 5 == 0 {
            print("Buzz");
        } else {
            print(i);
        }
    }
    return 0;
}
```

Output:

```text
1
2
Fizz
4
Buzz
Fizz
7
8
Fizz
Buzz
11
Fizz
13
14
FizzBuzz
```

## Pointers and `unsafe`

Address-of, mutable pointers, dereference and field access through a pointer.

```zag
struct Counter {
    value: i32
}

fn main() -> i32 {
    mut n: i32 = 7;
    let p: *mut i32 = &mut n;

    unsafe {
        *p = *p + 1;
        print(*p);
    }
    print(n);

    mut c = Counter { value: 0 };
    let cp: *mut Counter = &mut c;
    unsafe {
        (*cp).value = 42;
        print((*cp).value);
    }
    return 0;
}
```

Output:

```text
8
8
42
```

## An error the compiler catches

```zag
fn main() -> i32 {
    let count: i64 = 1;
    let total: i32 = count;
    return 0;
}
```

`zag check main.zag` exits 1 and prints:

```text
main.zag:3:22: error: variable 'total' declared as i32, initializer has type i64
  hint: use an explicit cast if the conversion is intended
```

## Adding a module to an existing project

1. Create `model.zag` next to `main.zag` with `fn` and `struct` declarations only.
2. Add `import model;` at the top of `main.zag`.
3. Call `model.thing(...)` or construct `model.Type { field: value }`.
4. `zag check main.zag`, then `zag run main.zag`.

Imports resolve against the standard library first: do not name a module
`math`, `strings`, `io`, `memory`, `platform` or `core`.