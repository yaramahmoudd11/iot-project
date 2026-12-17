(() => {
  const hosted = 'https://sitewatch-dashboard-gamma.vercel.app';
  if (parent === window) return;
  let last = 0;
  function size() {
    const height = Math.ceil(document.body.getBoundingClientRect().height);
    if (height === last) return;
    last = height;
    parent.postMessage({type:'sitewatch-cv-height',height},hosted);
  }
  addEventListener('message', event => {
    if (event.origin !== hosted || event.source !== parent) return;
    if (event.data?.type === 'sitewatch-cv-theme') {
      document.documentElement.dataset.theme = event.data.theme === 'light' ? 'light' : 'dark';
    }
  });
  new ResizeObserver(size).observe(document.body);
  addEventListener('load',size);
  size();
})();
