// issue 442
module streaming_wider_rhs (
	input logic [3:0] a, b,
	output logic [3:0] d, d2
);
	assign {>>{d}} = {a, b};
	always_comb {>>{d2}} = {a, b};

	always_comb begin
		assert(d === a);
		assert(d2 === a);
	end
endmodule
