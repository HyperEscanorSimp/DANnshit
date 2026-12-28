const $ = (id) => document.getElementById(id);
const names = {
  connected: 'Connected to DAN on this computer.',
  connecting: 'Connecting to DAN...',
  offline: 'Paired. Waiting for DAN to start.',
  denied: 'DAN no longer accepts this pairing. Unpair and pair again.',
  unpaired: 'Not paired with DAN.',
};

async function send(m) {
  const r = await chrome.runtime.sendMessage(m);
  if (r.error) return ($('status').textContent = r.error);
  $('status').textContent = names[r.state] || names.offline;
  $('form').hidden = r.paired;
  $('unpair').hidden = !r.paired;
}

$('form').onsubmit = (e) => {
  e.preventDefault();
  send({op: 'pair', code: $('code').value});
};
$('unpair').onclick = () => send({op: 'unpair'});
send({op: 'status'});
setTimeout(() => send({op: 'status'}), 800);
