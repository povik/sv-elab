module top(input logic [1:0] a, input logic sel);
	task incr(input logic [1:0] x, output logic [1:0] xx);
		xx = x + 1;
	endtask

	logic [1:0] arr[1:0];
	always_comb begin
		arr = {0, 0};
		incr(a, arr[sel]);
	end

	always_comb begin
		if (sel !== 'x) begin
			automatic logic [1:0] a1;
			a1 = a + 1;
			assert(arr[sel] === a1);
			assert(arr[~sel] === '0);
		end
	end
endmodule

module top_output_pattern(input logic [1:0] x, output logic [1:0] y);
	task t(input logic [1:0] i, output logic [1:0] o);
		o = i + 2'd1;
	endtask

	logic a, b;
	always_comb begin
		t(x, '{a, b});
		y = {a, b};
		assert(y === (x + 2'd1));
	end
endmodule
