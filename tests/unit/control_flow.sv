module test_cfg_join_complete(input logic a, b);
	function automatic [3:0] f(input logic a, b);
		if (a) begin
			if (b)
				return 4'd1;
		end
		if (a)
			return 4'd2;
		return 4'd3;
	endfunction

	always_comb begin
		if (^a !== 'x && ^b !== 'x)
			assert(f(a, b) == (a ? (b ? 4'd1 : 4'd2) : 4'd3));
	end
endmodule
