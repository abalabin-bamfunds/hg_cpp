export function registerBrowserCodecs(registry) {
    registry.register("test.browser-provider-series", 1, () => ({
        encode(value) {
            if (typeof value?.amount !== "bigint") {
                throw new TypeError("browser provider series requires BigInt amount");
            }
            return value.amount;
        },
        decode(value) { return {amount: value}; },
    }));
    registry.register("integration.word", 1, () => ({
        encode(value) {
            if (typeof value?.amount !== "bigint") throw new TypeError("integration.word requires BigInt amount");
            return value.amount;
        },
        decode(value) { return {amount: value}; },
    }));
    registry.register("integration.blob", 1, () => ({
        encode(value) { return value; },
        decode(value) { return value; },
    }));
}
