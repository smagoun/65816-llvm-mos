unsigned short fib(unsigned short n) {
    if (n < 2) return n;
    return fib(n - 1) + fib(n - 2);
}
