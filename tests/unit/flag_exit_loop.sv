// A loop whose exit is a flag that the body sets, with no `break` (issue #157).
// At `i == 0` every path through the body sets `done`, so after that iteration
// the condition is the constant 0 under any input, and unrolling ends there.
// The result is checked against the same count taken by a plainly bounded loop.
module test_flag_exit_loop(a);
  parameter W = 8;
  input [W-1:0] a;

  logic [$clog2(W)-1:0] i;
  logic done;
  logic [$clog2(W)-1:0] n;
  always_comb begin
    done = 0;
    n = W - 1;
    for (i = W - 2; done == 0; i = i - 1) begin
      if (a[i+1] != a[i]) begin
        n = W - 2 - i;
        done = 1;
      end else if (i == 0) begin
        n = W - 1;
        done = 1;
      end
    end
  end

  // the same count: how many bits below the MSB repeat it
  logic [$clog2(W)-1:0] ref_n;
  logic run;
  always_comb begin
    ref_n = 0;
    run = 1;
    for (integer k = W - 2; k >= 0; k--) begin
      run = run && (a[k] == a[W-1]);
      if (run)
        ref_n = ref_n + 1;
    end
  end

  always_comb begin
    if (^a !== 'x)
      assert(n == ref_n);
  end
endmodule

// The same, as a `while` loop with the flag in its condition.
module test_flag_exit_while(a);
  parameter W = 6;
  input [W-1:0] a;

  integer i;
  logic found;
  logic [$clog2(W):0] first_one;
  always_comb begin
    found = 0;
    i = 0;
    first_one = W;
    while (!found) begin
      if (a[i]) begin
        first_one = i;
        found = 1;
      end else if (i == W - 1) begin
        found = 1;
      end
      i = i + 1;
    end
  end

  logic [$clog2(W):0] ref_first;
  always_comb begin
    ref_first = W;
    for (integer k = W - 1; k >= 0; k--)
      if (a[k])
        ref_first = k;
  end

  always_comb begin
    if (^a !== 'x)
      assert(first_one == ref_first);
  end
endmodule
