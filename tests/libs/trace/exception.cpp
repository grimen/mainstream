// SPDX-License-Identifier: Apache-2.0
static void throwing()
{
    throw 42;
}
static void after_throw()
{
    asm volatile("" ::: "memory");
}
int main()
{
    try {
        throwing();
    }
    catch (int) {
    }
    after_throw();
}
