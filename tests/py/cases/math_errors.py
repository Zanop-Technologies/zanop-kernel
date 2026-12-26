import math
def show(f, args):
    try:
        print("no error:", f(*args))
    except ValueError as e:
        print("ValueError:", e)
    except OverflowError as e:
        print("OverflowError:", e)
    except ZeroDivisionError as e:
        print("ZeroDivisionError:", e)
    except TypeError as e:
        print("TypeError:", e)
show(lambda: math.sqrt(-1), [])
show(lambda: math.log(0), [])
show(lambda: math.log(-1, 2), [])
show(lambda: math.log(5, 1), [])
show(lambda: math.log10(-5), [])
show(lambda: math.pow(0, -1), [])
show(lambda: math.pow(-8, 0.5), [])
show(lambda: math.pow(10, 400), [])
show(lambda: math.exp(1000), [])
show(lambda: math.sin(math.inf), [])
show(lambda: math.acos(1.5), [])
show(lambda: math.fmod(1, 0), [])
show(lambda: math.floor(math.inf), [])
show(lambda: math.ceil(math.nan), [])
show(lambda: math.floor(math.pow(10, 30)), [])
show(lambda: int(math.inf), [])
show(lambda: math.sqrt('4'), [])
show(lambda: math.sqrt(), [])
show(lambda: math.pow(1), [])
show(lambda: math.log(), [])
show(lambda: math.floor(None), [])
try:
    math.exp(1000)
except ArithmeticError as e:
    print("ArithmeticError:", e)
try:
    math.nope
except AttributeError as e:
    print(e)
