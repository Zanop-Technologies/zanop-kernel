# nesting: inner handlers, propagation through calls, re-raise
def inner(n):
    if n == 0:
        raise ValueError("deep")
    return inner(n - 1)

def middle():
    try:
        inner(5)
    except KeyError:
        print("wrong handler")
    finally:
        print("middle finally")

try:
    middle()
except ValueError as e:
    print("outer", e)

# locals still work after unwinding out of nested calls
def after():
    v = 10
    try:
        inner(3)
    except ValueError:
        v = v + 1
    return v

print(after())

# bare raise re-raises the exception being handled
try:
    try:
        x = 1 / 0
    except ZeroDivisionError:
        print("log")
        raise
except ZeroDivisionError as e:
    print("reraised", e)

# the inner try handles its own error and the outer one keeps going
try:
    try:
        raise IndexError("inner")
    except IndexError as e:
        print("inner", e)
    raise KeyError("outer")
except KeyError as e:
    print("outer", e)

# an exception in a handler replaces the original, inside a loop
total = 0
for i in range(5):
    try:
        try:
            if i % 2 == 0:
                raise ValueError(i)
            total = total + i
        except ValueError as e:
            raise RuntimeError("wrapped " + str(e))
    except RuntimeError as e:
        print(e)
print(total)

def reraise_helper():
    raise

try:
    try:
        raise TypeError("via helper")
    except TypeError:
        reraise_helper()
except TypeError as e:
    print(e)
