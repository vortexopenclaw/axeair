// A spec that sends a real request gets its error back at any time, often while
// an unrelated spec runs, and the console.error of that request then fails the
// wrong spec. So no request leaves the browser here, and the spec that sends one
// always fails: use provideHttpClientTesting(). Script and source map loads
// (stack traces) go through.
const realRequests: string[] = [];
const xhrOpen = XMLHttpRequest.prototype.open;
XMLHttpRequest.prototype.open = function (this: XMLHttpRequest, method: string, url: string | URL, ...rest: any[]) {
  if (!/\.js(\.map)?$/.test(String(url).split('?')[0])) {
    realRequests.push(`${method} ${url}`);
    throw new Error(`Real HTTP request in a spec: ${method} ${url}`);
  }
  return (xhrOpen as any).call(this, method, url, ...rest);
} as typeof xhrOpen;

beforeEach(() => {
  spyOn(console, 'error').and.callThrough();
});

afterEach(() => {
  expect(console.error).not.toHaveBeenCalled();
  expect(realRequests.splice(0)).withContext('real HTTP requests').toEqual([]);
});
